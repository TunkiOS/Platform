#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "../Posix/metal.inc"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed: %s\n", #x); abort(); } } while (0)
static int opens, fallbacks, releases, commits;
static int targets[] = {1, 2};
static void release(void *p) { CHECK(p); releases++; }
static const char *name(void *p) { return p == targets ? "Intel" : "JIT"; }
static void properties(void *p, TKPMetal_device_properties *out) {
    *out = (TKPMetal_device_properties){ .max_buffer_length = *(int *)p * 1024 };
}
static bool fail(void *p, char **error) { (void)p; (void)error; commits++; return false; }
static void dispose(char *s) { free(s); }
static const TKPMetalOperations ops = {
    .string_free = dispose, .device_name = name, .device_properties_get = properties,
    .device_release = release, .command_buffer_commit = fail,
};
static TKPStatus primary(uint32_t version, size_t index, TKPMetalDevice *out) {
    CHECK(version == 1);
    opens++;
    if (index) return kTKPStatusUnavailable;
    out->operations = &ops;
    out->handle = targets;
    return kTKPStatusSuccess;
}
static TKPStatus fallback(uint32_t version, size_t index, TKPMetalDevice *out) {
    CHECK(version == 1 && index == 1);
    fallbacks++;
    out->operations = &ops;
    out->handle = targets + 1;
    return kTKPStatusSuccess;
}
static const char program[] = "kernel void k() {}";
#ifdef __APPLE__
static TKPStatus from_source(uint32_t version, void *device, const char *source, size_t length,
                             const TKPMetalCompileOptions *options, void **library, char **message) {
    CHECK(version == 1 && device == targets && source == program && length == strlen(program) && !options);
    (void)message;
    *library = targets;
    return kTKPStatusSuccess;
}
static void source_checks(const TKPMetalInterface *api, const TKPMetalDevice *a, const TKPMetalDevice *b) {
    void *library = targets;
    metal_source_primary = from_source;
    // This file has its own copy of the provider, whose symbols it can set.
    CHECK(!metal_new_library_with_source(a, program, strlen(program), NULL, &library, NULL) && library == targets);
    // The other provider has none, and the first one's is not used for it.
    char *message = NULL;
    CHECK(metal_new_library_with_source(b, program, strlen(program), NULL, &library, &message) == kTKPStatusUnsupported);
    CHECK(!library && message);
    api->freeMessage(message);
    metal_source_primary = NULL;
}
#else
static bool refuse;
static void *load(void *device, const void *bytes, size_t length, char **error) {
    CHECK(device == targets && length == 4 && !memcmp(bytes, "MTLB", 4));
    if (refuse) { *error = malloc(4); strcpy(*error, "bad"); return NULL; }
    return targets + 1;
}
static TKPStatus compile(uint32_t version, const char *source, size_t length, const TKPMetalCompileOptions *options,
                         void **library, size_t *size, char **message) {
    CHECK(version == 1 && source == program && length == strlen(program));
    if (options) { metal_message(message, "wrong"); return kTKPStatusInvalid; }
    *library = malloc(4);
    memcpy(*library, "MTLB", *size = 4);
    return kTKPStatusSuccess;
}
static void source_checks(const TKPMetalInterface *api, const TKPMetalDevice *a, const TKPMetalDevice *b) {
    (void)b;
    void *library = targets;
    char *message = NULL;
    TKPMetalOperations loading = ops;
    loading.device_new_library_with_data = load;
    TKPMetalDevice device = *a;
    size_t length = strlen(program);
    CHECK(metal_compile_library(&device, program, length, NULL, compile, &library, &message) == kTKPStatusUnsupported);
    CHECK(!library && message);
    api->freeMessage(message);
    device.operations = &loading;
    CHECK(metal_compile_library(&device, program, length, NULL, NULL, &library, &message) == kTKPStatusUnsupported && message);
    api->freeMessage(message);
    CHECK(!metal_compile_library(&device, program, length, NULL, compile, &library, &message));
    CHECK(library == targets + 1 && !message);
    TKPMetalCompileOptions options = { .size = sizeof options };
    CHECK(metal_compile_library(&device, program, length, &options, compile, &library, &message) == kTKPStatusInvalid);
    CHECK(!library && !strcmp(message, "wrong"));
    api->freeMessage(message);
    refuse = true;
    CHECK(metal_compile_library(&device, program, length, NULL, compile, &library, &message) == kTKPStatusInvalid);
    CHECK(!library && !strcmp(message, "bad"));
    api->freeMessage(message);
}

// A kernel compiled by libTKPMetalCompiler, run on the device.
static void source_live(const TKPMetalInterface *api, const TKPMetalDevice *device) {
    static const char text[] =
        "#include <metal_stdlib>\nusing namespace metal;\n"
        "kernel void squares(device uint *out [[buffer(0)]], constant uint &add [[buffer(1)]], uint i [[thread_position_in_grid]]) {\n"
        "    out[i] = i * i + add * SCALE;\n}\n";
    const TKPMetalOperations *v = device->operations;
    TKPMetalMacro macro = { "SCALE", "2" };
    TKPMetalCompileOptions options = { .size = sizeof options, .macros = &macro, .macroCount = 1 };
    void *library = NULL;
    char *message = NULL, *error = NULL;
    TKPStatus status = api->newLibraryWithSource(device, text, strlen(text), &options, &library, &message);
    if (status == kTKPStatusUnsupported || status == kTKPStatusUnavailable) {
        printf("source not compiled: %s\n", message ? message : "");
        api->freeMessage(message);
        return;
    }
    if (status) fprintf(stderr, "%s\n", message ? message : "");
    CHECK(!status && library);
    void *function = v->library_new_function_with_name(library, "squares", &error);
    CHECK(function);
    void *pipeline = v->device_new_compute_pipeline_state_with_function(device->handle, function, &error);
    CHECK(pipeline);
    void *buffer = v->device_new_buffer(device->handle, NULL, 64 * 4, 0, &error);
    void *queue = v->device_new_command_queue(device->handle, &error);
    CHECK(buffer && queue);
    void *command = v->command_queue_command_buffer(queue, &error);
    CHECK(command);
    void *encoder = v->command_buffer_compute_command_encoder(command, &error);
    uint32_t add = 5;
    CHECK(encoder && v->compute_encoder_set_compute_pipeline_state(encoder, pipeline, &error));
    CHECK(v->compute_encoder_set_buffer(encoder, buffer, 0, 0, &error));
    CHECK(v->compute_encoder_set_bytes(encoder, &add, sizeof add, 1, &error));
    CHECK(v->compute_encoder_dispatch_threads(encoder, (TKPMetalSize){64, 1, 1}, (TKPMetalSize){8, 1, 1}, &error));
    CHECK(v->compute_encoder_end(encoder, &error));
    CHECK(v->command_buffer_commit(command, &error) && v->command_buffer_wait_until_completed(command, &error));
    uint32_t *values = v->buffer_contents(buffer);
    for (uint32_t i = 0; i < 64; i++) CHECK(values[i] == i * i + 10);
    v->command_buffer_release(command);
    v->command_queue_release(queue);
    v->buffer_release(buffer);
    v->compute_pipeline_release(pipeline);
    v->function_release(function);
    v->library_release(library);
    CHECK(!error);
    puts("source compiled and run");
}
#endif
int main(int argc, char **argv) {
    (void)argv;
    const TKPInterface *platform = TKPGetInterface(kTKPVersion);
    CHECK(!platform->extension(kTKPMetalExtension, 0));
    const TKPMetalInterface *api = platform->extension(kTKPMetalExtension, 1);
    CHECK(api && api->size == sizeof *api && api->version == 1);
    TKPMetalDevice a, b;
    CHECK(metal_select(0, NULL, primary, fallback) == kTKPStatusInvalid);
    CHECK(metal_select(0, &a, NULL, NULL) == kTKPStatusUnavailable && !a.handle);
    CHECK(!metal_select(0, &a, primary, fallback));
    CHECK(!metal_select(1, &b, primary, fallback));
#ifdef __APPLE__
    CHECK(a.backend == kTKPMetalNative && b.backend == kTKPMetalAirJITD);
#endif
    TKPMetal_device_properties props;
    a.operations->device_properties_get(a.handle, &props);
    CHECK(props.max_buffer_length == 1024);
    b.operations->device_properties_get(b.handle, &props);
    CHECK(props.max_buffer_length == 2048);
    CHECK(!a.operations->command_buffer_commit(a.handle, NULL));
    CHECK(opens == 2 && fallbacks == 1 && commits == 1);
    CHECK(api->newLibraryWithSource && api->freeMessage);
    void *library = targets;
    TKPMetalCompileOptions wrong = {0};
    CHECK(api->newLibraryWithSource(NULL, program, 0, NULL, &library, NULL) == kTKPStatusInvalid && !library);
    CHECK(api->newLibraryWithSource(&a, NULL, 0, NULL, &library, NULL) == kTKPStatusInvalid);
    CHECK(api->newLibraryWithSource(&a, program, 0, NULL, NULL, NULL) == kTKPStatusInvalid);
    CHECK(api->newLibraryWithSource(&a, program, 0, &wrong, &library, NULL) == kTKPStatusInvalid);
    source_checks(api, &a, &b);
    a.operations->device_release(a.handle);
    b.operations->device_release(b.handle);
    CHECK(releases == 2);
    if (argc == 1) return 0;
    CHECK(!api->openDevice(0, &a));
    const TKPMetalOperations *v = a.operations;
    printf("device %s\n", v->device_name(a.handle));
    char *error = NULL;
    void *buffer = v->device_new_buffer(a.handle, NULL, 4096, 0, &error);
    CHECK(buffer && v->buffer_length(buffer) == 4096);
    void *queue = v->device_new_command_queue(a.handle, &error);
    CHECK(queue);
    void *command = v->command_queue_command_buffer(queue, &error);
    CHECK(command);
    void *blit = v->command_buffer_blit_command_encoder(command, &error);
    CHECK(blit && v->blit_encoder_fill_buffer(blit, buffer, 0, 4096, 0x5a, &error));
    CHECK(v->blit_encoder_end(blit, &error));
    CHECK(v->command_buffer_commit(command, &error));
    CHECK(v->command_buffer_wait_until_completed(command, &error));
    unsigned char *bytes = v->buffer_contents(buffer);
    for (int i = 0; i < 4096; i++) CHECK(bytes[i] == 0x5a);
    v->command_buffer_release(command);
    v->command_queue_release(queue);
    v->buffer_release(buffer);
#ifndef __APPLE__
    source_live(api, &a);
#endif
    v->device_release(a.handle);
    CHECK(!error);
    return 0;
}
