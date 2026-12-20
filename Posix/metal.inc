#include "TKPMetal.h"
#include <dlfcn.h>

// Keep providers resident. Async callbacks can outlive the last device.
static pthread_once_t metal_once = PTHREAD_ONCE_INIT;
static TKPMetalOpen metal_primary, metal_fallback;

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

#ifdef __APPLE__
static TKPMetalOpen metal_provider(const char *path) {
    void *module = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!module) return NULL;
    TKPMetalOpen open_device = (TKPMetalOpen)dlsym(module, "TKPMetalOpenDevice");
    if (!open_device) dlclose(module);
    return open_device;
}

static void metal_load(void) {
    metal_primary = metal_provider("/usr/lib/libTKPMetalNative.dylib");
    metal_fallback = metal_provider("/usr/lib/libTKPMetalAirJITD.dylib");
}
#else
static TKPMetalOperations metal_vulkan;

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

static const TKPMetalInterface metal_interface = {
    sizeof(TKPMetalInterface), kTKPMetalVersion, metal_open
};
