// libTKPMetalCompiler, opened as the Metal extension opens it:
//   metal_compiler_tests <library> <an empty directory>
#include <dirent.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "TKPMetal.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed, line %d: %s (%s)\n", __LINE__, #x, message ? message : ""); return 1; } } while (0)

static const char program[] =
    "#include <metal_stdlib>\nusing namespace metal;\n"
    "struct In { float3 position [[attribute(0)]]; float2 uv [[attribute(1)]]; };\n"
    "struct Out { float4 position [[position]]; float2 uv; };\n"
    "struct Uniforms { float4x4 transform; packed_float3 light; float strength; };\n"
    "vertex Out draw_vertex(In in [[stage_in]], constant Uniforms &u [[buffer(1)]]) {\n"
    "    Out out; out.position = u.transform * float4(in.position, 1); out.uv.yx = in.uv.xy; return out;\n}\n"
    "fragment half4 draw_fragment(Out in [[stage_in]], texture2d<float> image [[texture(0)]], constant Uniforms &u [[buffer(0)]]) {\n"
    "    constexpr sampler smooth(filter::linear);\n"
    "    float4 color = image.sample(smooth, in.uv);\n    if (color.a < 0.5) discard_fragment();\n"
    "    return half4(half3(saturate(color.rgb * u.strength + float3(u.light))), 1.0h);\n}\n"
    "kernel void sum(device atomic_uint &total [[buffer(0)]], const device uint *in [[buffer(1)]], uint i [[thread_position_in_grid]]) {\n"
    "    atomic_fetch_add_explicit(&total, in[i], memory_order_relaxed);\n}\n";
static const char counted[] = "#ifndef COUNT\n#error no count\n#endif\nusing namespace metal;\n"
    "kernel void k(device float *o [[buffer(0)]]) { o[COUNT] = sin(o[0]); }\n";

static int contains(const void *bytes, size_t size, const char *text) {
    size_t length = strlen(text);
    for (size_t i = 0; i + length <= size; i++) if (!memcmp((const char *)bytes + i, text, length)) return 1;
    return 0;
}

// How many files there are with this ending; `path` gets the last.
static int files(const char *directory, const char *ending, char *path, size_t size) {
    int count = 0;
    DIR *entries = opendir(directory);
    if (!entries) return 0;
    for (struct dirent *entry; (entry = readdir(entries));) {
        size_t length = strlen(entry->d_name), tail = strlen(ending);
        if (length < tail || strcmp(entry->d_name + length - tail, ending)) continue;
        snprintf(path, size, "%s/%s", directory, entry->d_name);
        count++;
    }
    closedir(entries);
    return count;
}

int main(int argc, char **argv) {
    char *message = NULL, path[4096];
    if (argc != 3) { fprintf(stderr, "usage: %s <library> <directory>\n", argv[0]); return 2; }
    void *module = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!module) { fprintf(stderr, "%s\n", dlerror()); return 1; }
    TKPMetalSourceCompiler compile;
    void *symbol = dlsym(module, "TKPMetalCompileSource");
    CHECK(symbol);
    memcpy(&compile, &symbol, sizeof symbol);
#define COMPILE(text, options, bytes, size) compile(kTKPMetalVersion, text, strlen(text), options, bytes, size, &message)

    void *first = NULL, *again = NULL;
    size_t size = 0, same = 0;
    CHECK(compile(2, program, strlen(program), NULL, &first, &size, &message) == kTKPStatusUnsupported);
    CHECK(compile(1, NULL, 0, NULL, &first, &size, &message) == kTKPStatusInvalid);
    TKPStatus status = COMPILE(program, NULL, &first, &size);
    CHECK(status == kTKPStatusSuccess);
    CHECK(size > 4 && !memcmp(first, "MTLB", 4));
    CHECK(contains(first, size, "draw_vertex") && contains(first, size, "draw_fragment") && contains(first, size, "sum"));

    // With a cache the bytes are the same, from the compiler or from there.
    TKPMetalCompileOptions options = { .size = sizeof options, .cacheDirectory = argv[2] };
    for (int i = 0; i < 2; i++) {
        CHECK(!COMPILE(program, &options, &again, &same) && same == size && !memcmp(first, again, size));
        free(again);
        CHECK(files(argv[2], ".metallib", path, sizeof path) == 1 && files(argv[2], ".pch", path, sizeof path) == 1);
    }
    // Damaged files are made again.
    for (int i = 0; i < 2; i++) {
        CHECK(files(argv[2], i ? ".pch" : ".metallib", path, sizeof path) == 1);
        FILE *file = fopen(path, "wb");
        CHECK(file && fputs("not one", file) >= 0 && !fclose(file));
        if (i) { CHECK(files(argv[2], ".metallib", path, sizeof path) == 1 && !remove(path)); }
        CHECK(!COMPILE(program, &options, &again, &same) && same == size && !memcmp(first, again, size));
        free(again);
    }
    free(first);

    // Macros and math are the options', and each has its own place.
    CHECK(COMPILE(counted, &options, &first, &size) == kTKPStatusInvalid && !first && message && strstr(message, "no count"));
    free(message);
    message = NULL;
    TKPMetalMacro macro = { "COUNT", "3" };
    options.macros = &macro;
    options.macroCount = 1;
    CHECK(!COMPILE(counted, &options, &first, &size) && contains(first, size, "air.fast_sin.f32"));
    free(first);
    options.safeMath = 1;
    CHECK(!COMPILE(counted, &options, &first, &size) && contains(first, size, "air.sin.f32"));
    free(first);

    // An error names what the source did.
    static const char *const wrong[][2] = {
        { "using namespace metal; fragment float4 f() { return missing_name; }", "missing_name" },
        { "using namespace metal; constant int n [[function_constant(0)]]; fragment float4 f() { return n; }", "function_constant" },
        { "static int f() { return 0; }", "no vertex, fragment or kernel" },
    };
    for (size_t i = 0; i < sizeof wrong / sizeof *wrong; i++) {
        CHECK(COMPILE(wrong[i][0], NULL, &first, &size) == kTKPStatusInvalid && !first && message && strstr(message, wrong[i][1]));
        free(message);
        message = NULL;
    }
    puts("ok");
    return 0;
}
