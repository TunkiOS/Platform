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
    v->device_release(a.handle);
    CHECK(!error);
    return 0;
}
