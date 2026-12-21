/* Smoke-test the dynamically loaded Linux backend with SDL's dummy drivers. */
#include "TKPLoader.h"
#include "TKPAudio.h"
#include "TKPBluetooth.h"
#include "TKPDisplay.h"
#include "TKPDesktop.h"
#include "TKPMediaLibrary.h"
#include "TKPInput.h"
#include "TKPLog.h"
#include "TKPWiFi.h"
#include "TKPWindowing.h"
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(condition) do { if (!(condition)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); exit(1); } } while (0)

static unsigned keys, redraws, callbacks, watched;
static void deliver(void *context, const TKPEvent *event) {
    (void)context;
    if (event->type == kTKPEventKey && event->u.key.keyCode == SDL_SCANCODE_A && event->u.key.down) keys++;
    if (event->type == kTKPEventWindowRedraw) redraws++;
}
static void callback(void *context) { (void)context; callbacks++; }
static void descriptor_ready(void *context, int descriptor, TKPWatchEvents events) {
    (void)context;
    char byte;
    if ((events & kTKPWatchReadable) && read(descriptor, &byte, 1) == 1) watched++;
}

int main(int argc, char **argv) {
    CHECK(argc == 3);
    TKPLibraryRef library = NULL;
    const TKPInterface *table = NULL;
    TKPStatus status = TKPLibraryOpen(argv[1], kTKPVersion, &table, &library);
    if (strcmp(argv[2], "disabled") == 0) {
        CHECK(status == kTKPStatusUnsupported && !table && !library);
        puts("Linux trait disabled");
        return 0;
    }
    CHECK(status == kTKPStatusSuccess);
    bool headless = strcmp(argv[2], "headless") == 0;
    CHECK(strcmp(table->name, headless ? "linux" : argv[2]) == 0);
    CHECK(table->extension(kTKPWiFiExtension, 0) == NULL);
    const TKPLogInterface *logging = table->extension(kTKPLogExtension, kTKPLogVersion);
    CHECK(logging && logging->create && logging->destroy && logging->write);
    TKPLogRef log = NULL;
    CHECK(logging->create("org.tunki.tests", "pal", &log) == kTKPStatusSuccess);
    logging->write(log, kTKPLogTypeDefault, "PAL smoke test");
    logging->destroy(log);
    const TKPWiFiInterface *wifi = table->extension(kTKPWiFiExtension, 1);
    const TKPDesktopInterface *desktop = table->extension(kTKPDesktopExtension, 1);
    if (strcmp(argv[2], "linux") == 0 || strcmp(argv[2], "chromeos") == 0) {
        CHECK(wifi && wifi->interfaceNames && wifi->currentNetwork);
        CHECK(desktop && desktop->batteryLevel);
        const TKPBluetoothInterface *bluetooth = table->extension(kTKPBluetoothExtension, 1);
        CHECK(bluetooth && bluetooth->state && bluetooth->publishServices && bluetooth->startAdvertising);
        if (strcmp(argv[2], "chromeos") == 0) CHECK(wifi->scan && wifi->join && wifi->leave && wifi->setHandler);
        else CHECK(desktop->colorScheme);
        char **interfaces = NULL;
        size_t interfaceCount = wifi->interfaceNames(&interfaces);
        for (size_t i = 0; i < interfaceCount; i++) table->free(interfaces[i]);
        table->free(interfaces);
        if (strcmp(argv[2], "linux") == 0) {
            /* An older caller sees the version 1 part; a newer one gets the launcher entry's members. */
            CHECK(desktop->version == kTKPDesktopVersion && desktop->size == offsetof(TKPDesktopInterface, setBadge));
            const TKPDesktopInterface *dock = table->extension(kTKPDesktopExtension, kTKPDesktopDockVersion);
            CHECK(dock && dock->version == kTKPDesktopDockVersion && dock->size == sizeof *dock);
            CHECK(dock->setBadge && dock->requestAttention && dock->cancelAttention && dock->setMenu && !dock->setDockPicture);
            CHECK(dock->setMenu(1, NULL, 0) == kTKPStatusUnsupported);
            uint64_t token = 5;
            CHECK(dock->requestAttention((TKPAttentionKind)9, &token) == kTKPStatusInvalid && token == 5);
        }
        if (desktop->colorScheme) CHECK(desktop->colorScheme() <= kTKPColorSchemeDark);
        CHECK(desktop->batteryLevel() <= 1);
    } else {
        CHECK(!wifi && !desktop);
    }
    TKPHost host = { .size = sizeof host, .deliverEvent = deliver };
    CHECK(table->initialize(&host) == kTKPStatusSuccess);
    const TKPFilesInterface *files = table->extension(kTKPFilesExtension, kTKPFilesVersion);
    const TKPMediaLibraryInterface *media = table->extension(kTKPMediaLibraryExtension, kTKPMediaLibraryVersion);
    if (strcmp(argv[2], "linux") == 0) {
        CHECK(files && files->version == 1 && files->start && files->perform && files->openReference);
        CHECK(media && media->version == 1 && media->start && media->perform && media->open);
        char path[] = "/tmp/tkp-linux-file-XXXXXX";
        int fd = mkstemp(path);
        CHECK(fd >= 0 && write(fd, "x", 1) == 1);
        close(fd);
        TKPFileDescriptor opened = { .size = sizeof opened };
        CHECK(files->open(path, kTKPFileRead, &opened) == kTKPStatusSuccess && opened.length == 1);
        close(opened.descriptor); unlink(path);
    } else if (headless || strcmp(argv[2], "sdl") == 0) {
        CHECK(!files && !media);
    }

    CHECK(table->displayCount() > 0);
    TKPDisplayInfo info = { .size = sizeof info };
    CHECK(table->displayInfo(0, &info) == kTKPStatusSuccess && info.frame.size.width > 0);
    TKPWindowConfig config = { .size = sizeof config, .title = "Linux PAL", .frame = {{0, 0}, {64, 64}} };
    TKPWindowRef window = NULL;
    CHECK(table->windowCreate(&config, &window) == kTKPStatusSuccess);
    TKPSurfaceKind kind = kTKPSurfaceNone;
    SDL_Window *native = table->windowNativeSurface(window, &kind);
    if (headless) {
        CHECK(!native && kind == kTKPSurfaceNone);
        CHECK(!table->extension(kTKPAudioExtension, 1));
        CHECK(!table->extension(kTKPInputExtension, 1));
        table->windowDestroy(window);
        table->shutdown();
        TKPLibraryClose(library);
        puts("LinuxCore PAL smoke test passed");
        return 0;
    }
    CHECK(native && kind == kTKPSurfaceSDL);
    table->windowSetVisible(window, true);
    table->windowSetTitle(window, "SDL title");
    CHECK(strcmp(SDL_GetWindowTitle(native), "SDL title") == 0);
    CHECK(table->clipboardSetText("Linux clipboard") == kTKPStatusSuccess);
    char *text = table->clipboardCopyText();
    CHECK(text && strcmp(text, "Linux clipboard") == 0);
    table->free(text);
    const TKPDisplayInterface *display = table->extension(kTKPDisplayExtension, 1);
    CHECK(display && display->present);
    uint32_t pixels[64 * 64] = {0};
    TKPPixelBuffer buffer = { .size = sizeof buffer, .pixels = pixels, .width = 64, .height = 64, .stride = 64 * 4, .format = kTKPPixelBgra8 };
    CHECK(display->present(window, &buffer) == kTKPStatusSuccess);
    SDL_Event key = { .key = { .type = SDL_EVENT_KEY_DOWN, .windowID = SDL_GetWindowID(native), .scancode = SDL_SCANCODE_A, .down = true } };
    CHECK(SDL_PushEvent(&key));
    table->windowRequestRedraw(window);
    CHECK(table->postCallback(callback, NULL) == kTKPStatusSuccess);
    for (unsigned i = 0; i < 10 && (!keys || !redraws || !callbacks); i++) table->pumpEvents(0.02);
    CHECK(keys && redraws && callbacks);
    int fds[2];
    TKPWatchRef watch = NULL;
    CHECK(pipe(fds) == 0);
    CHECK(table->watchDescriptor(fds[0], kTKPWatchReadable, descriptor_ready, NULL, &watch) == kTKPStatusSuccess);
    CHECK(write(fds[1], "x", 1) == 1);
    for (unsigned i = 0; i < 10 && !watched; i++) table->pumpEvents(0);
    CHECK(watched == 1);
    table->unwatchDescriptor(watch);
    close(fds[0]);
    close(fds[1]);
    const TKPAudioInterface *audio = table->extension(kTKPAudioExtension, 1);
    CHECK(audio && audio->streamCreate);
    TKPAudioStreamConfig audioConfig = { .size = sizeof audioConfig, .direction = kTKPAudioOutput,
        .format = { .size = sizeof(TKPAudioFormat), .sampleFormat = kTKPSampleFloat32, .sampleRate = 48000, .channels = 2 },
        .mode = kTKPAudioModeQueue, .queueFrames = 128 };
    TKPAudioStreamRef stream = NULL;
    CHECK(audio->streamCreate(&audioConfig, &stream) == kTKPStatusSuccess);
    float samples[256] = {0};
    CHECK(audio->streamWrite(stream, samples, 128) == 128);
    CHECK(audio->queuedFrames(stream) == 128);
    CHECK(audio->streamWrite(stream, samples, 1) == 0);
    CHECK(audio->streamStart(stream) == kTKPStatusSuccess);
    audio->streamDestroy(stream);
    const TKPInputInterface *input = table->extension(kTKPInputExtension, 1);
    TKPInputHandler handler = { .size = sizeof handler };
    CHECK(input && input->start(&handler) == kTKPStatusSuccess);
    input->stop();
    table->windowDestroy(window);
    table->shutdown();
    TKPLibraryClose(library);
    printf("%s PAL smoke test passed\n", argv[2]);
    return 0;
}
