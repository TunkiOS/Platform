#include "TKPMetal.h"
#include <dlfcn.h>

// Keep providers resident. Async callbacks can outlive the last device.
static pthread_once_t metal_once = PTHREAD_ONCE_INIT;
static TKPMetalOpen metal_primary, metal_fallback;

static void metal_message(char **out, const char *text) {
    if (!out) return;
    size_t size = strlen(text) + 1;
    if ((*out = malloc(size))) memcpy(*out, text, size);
}

static TKPStatus metal_select(size_t index, TKPMetalDevice *out,
                              TKPMetalOpen primary, TKPMetalOpen fallback) {
    if (!out) return kTKPStatusInvalid;
    *out = (TKPMetalDevice){0};
    TKPMetalOpen candidates[] = { primary, fallback };
    TKPStatus status = kTKPStatusUnavailable;
    for (size_t i = 0; i < 2; ++i) {
        if (!candidates[i]) continue;
        TKPMetalDevice device = {0};
        status = candidates[i](kTKPMetalVersion, index, &device);
        if (status != kTKPStatusSuccess) continue;
        const TKPMetalOperations *ops = device.operations;
        if (device.handle && ops && ops->device_release && ops->string_free &&
            ops->device_name && ops->device_properties_get) {
#ifdef __APPLE__
            device.backend = i ? kTKPMetalAirJITD : kTKPMetalNative;
#else
            device.backend = kTKPMetalVulkan;
#endif
            *out = device;
            return kTKPStatusSuccess;
        }
        if (device.handle && ops && ops->device_release) ops->device_release(device.handle);
        status = kTKPStatusUnsupported;
    }
    return status;
}

static bool metal_source_valid(const TKPMetalDevice *device, const char *source, const TKPMetalCompileOptions *options) {
    return device && device->handle && device->operations && source &&
           (!options || (options->size >= sizeof *options && (options->macros || !options->macroCount)));
}

#ifdef __APPLE__
// Of the native and the AirJITD provider, where they have it.
static TKPMetalSourceProvider metal_source_primary, metal_source_fallback;

static TKPStatus metal_new_library_with_source(const TKPMetalDevice *device, const char *source, size_t length,
                                               const TKPMetalCompileOptions *options, TKPMetal_handle *library,
                                               char **message) {
    if (library) *library = NULL;
    if (message) *message = NULL;
    if (!library || !metal_source_valid(device, source, options)) return kTKPStatusInvalid;
    TKPMetalSourceProvider provider = device->backend == kTKPMetalNative ? metal_source_primary
                                    : device->backend == kTKPMetalAirJITD ? metal_source_fallback : NULL;
    if (!provider) {
        metal_message(message, "this Metal provider does not compile source");
        return kTKPStatusUnsupported;
    }
    return provider(kTKPMetalVersion, device->handle, source, length, options, library, message);
}

static TKPMetalOpen metal_provider(const char *path, TKPMetalSourceProvider *source) {
    void *module = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!module) return NULL;
    TKPMetalOpen open_device = (TKPMetalOpen)dlsym(module, "TKPMetalOpenDevice");
    if (!open_device) dlclose(module);
    else *source = (TKPMetalSourceProvider)dlsym(module, "TKPMetalNewLibraryWithSource");
    return open_device;
}

static void metal_load(void) {
    metal_primary = metal_provider("/usr/lib/libTKPMetalNative.dylib", &metal_source_primary);
    metal_fallback = metal_provider("/usr/lib/libTKPMetalAirJITD.dylib", &metal_source_fallback);
}
#else
static TKPMetalOperations metal_vulkan;

// libTKPMetalCompiler, which brings the Swift runtime with it, so it is
// opened only for a program that passes source.
static pthread_once_t metal_compiler_once = PTHREAD_ONCE_INIT;
static TKPMetalSourceCompiler metal_compiler;

static void metal_compiler_load(void) {
    void *module = dlopen("libTKPMetalCompiler.so", RTLD_NOW | RTLD_LOCAL);
    if (!module) return;
    void *symbol = dlsym(module, "TKPMetalCompileSource");
    if (symbol) memcpy(&metal_compiler, &symbol, sizeof symbol);
    else dlclose(module);
}

static TKPStatus metal_compile_library(const TKPMetalDevice *device, const char *source, size_t length,
                                       const TKPMetalCompileOptions *options, TKPMetalSourceCompiler compiler,
                                       TKPMetal_handle *library, char **message) {
    if (library) *library = NULL;
    if (message) *message = NULL;
    if (!library || !metal_source_valid(device, source, options)) return kTKPStatusInvalid;
    const TKPMetalOperations *ops = device->operations;
    if (!compiler || !ops->device_new_library_with_data) {
        metal_message(message, compiler ? "this device takes no compiled library" : "libTKPMetalCompiler.so is not installed");
        return kTKPStatusUnsupported;
    }
    void *bytes = NULL;
    size_t size = 0;
    TKPStatus status = compiler(kTKPMetalVersion, source, length, options, &bytes, &size, message);
    if (status != kTKPStatusSuccess) return status;
    char *error = NULL;
    *library = ops->device_new_library_with_data(device->handle, bytes, size, &error);
    free(bytes);
    if (!*library) metal_message(message, error ? error : "the device refused the compiled library");
    if (error) ops->string_free(error);
    return *library ? kTKPStatusSuccess : kTKPStatusInvalid;
}

static TKPStatus metal_new_library_with_source(const TKPMetalDevice *device, const char *source, size_t length,
                                               const TKPMetalCompileOptions *options, TKPMetal_handle *library,
                                               char **message) {
    pthread_once(&metal_compiler_once, metal_compiler_load);
    return metal_compile_library(device, source, length, options, metal_compiler, library, message);
}

static TKPStatus metal_vulkan_open(uint32_t version, size_t index, TKPMetalDevice *out) {
    if (version != kTKPMetalVersion) return kTKPStatusUnsupported;
    char *error = NULL;
    // The common default-device request needs just one enumeration.
    if (index == 0) {
        TKPMetal_handle first = NULL;
        int64_t n = metal_vulkan.copy_all_devices(&first, 1, &error);
        if (error) metal_vulkan.string_free(error);
        if (n <= 0 || !first) {
            if (first) metal_vulkan.device_release(first);
            return kTKPStatusUnavailable;
        }
        out->handle = first;
        out->operations = &metal_vulkan;
        return kTKPStatusSuccess;
    }
    int64_t count = metal_vulkan.copy_all_devices(NULL, 0, &error);
    if (error) metal_vulkan.string_free(error);
    if (count <= 0 || index >= (uint64_t)count || index >= SIZE_MAX / sizeof(TKPMetal_handle)) return kTKPStatusUnavailable;
    TKPMetal_handle *devices = calloc(index + 1, sizeof *devices);
    if (!devices) return kTKPStatusNoMemory;
    error = NULL;
    count = metal_vulkan.copy_all_devices(devices, index + 1, &error);
    if (error) metal_vulkan.string_free(error);
    for (size_t i = 0; i < index; i++)
        if (devices[i]) metal_vulkan.device_release(devices[i]);
    TKPMetal_handle handle = devices[index];
    free(devices);
    if (!handle || count <= (int64_t)index) {
        if (handle) metal_vulkan.device_release(handle);
        return kTKPStatusUnavailable;
    }
    out->handle = handle;
    out->operations = &metal_vulkan;
    return kTKPStatusSuccess;
}

static void metal_load(void) {
    void *module = dlopen("libmetal2vulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!module) return;
    uint32_t (*version)(void) = (uint32_t (*)(void))dlsym(module, "m2v_abi_version");
    if (!version || version() != 11) goto incompatible;
#define TKP_BIND(name) do { \
    void *symbol = dlsym(module, "m2v_" #name); \
    if (!symbol) goto incompatible; \
    memcpy(&metal_vulkan.name, &symbol, sizeof symbol); \
} while (0);
#include "metal_symbols.inc"
#undef TKP_BIND
    metal_primary = metal_vulkan_open;
    return;
incompatible:
    dlclose(module);
}
#endif

static TKPStatus metal_open(size_t index, TKPMetalDevice *out) {
    pthread_once(&metal_once, metal_load);
    return metal_select(index, out, metal_primary, metal_fallback);
}

static void metal_free_message(char *message) { free(message); }

static const TKPMetalInterface metal_interface = {
    sizeof(TKPMetalInterface), kTKPMetalVersion, metal_open, metal_new_library_with_source, metal_free_message
};
