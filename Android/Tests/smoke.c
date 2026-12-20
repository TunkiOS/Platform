#define _GNU_SOURCE
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <android/log.h>
#include <string.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
#include "TKP.h"
#include "TKPAudio.h"
#include "TKPBluetooth.h"
#include "TKPDesktop.h"
#include "TKPFiles.h"
#include "TKPMedia.h"
#include "TKPMediaLibrary.h"
#include "TKPNetwork.h"
#include "TKPPermissions.h"
#include "TKPStorage.h"
#include "TKPWiFi.h"

#define CHECK(condition) do { if (!(condition)) { __android_log_print(ANDROID_LOG_ERROR, "TKPSmoke", "FAIL line %d: %s", __LINE__, #condition); return 1; } } while (0)
static void event(void *context, const TKPEvent *value) { (void)context; (void)value; }
static bool file_completed, library_completed;
static TKPAccessResult file_result, library_result;
static void file_completion(void *context, uint64_t request, const TKPFileReply *reply) {
    (void)context; (void)request; file_completed = true; file_result = reply->result;
}
static void library_completion(void *context, uint64_t request, const TKPMediaLibraryReply *reply) {
    (void)context; (void)request; library_completed = true; library_result = reply->result;
}
static int catalog_test(const TKPInterface *pal) {
    const TKPFilesInterface *files = pal->extension(kTKPFilesExtension, kTKPFilesVersion);
    const TKPMediaLibraryInterface *library = pal->extension(kTKPMediaLibraryExtension, kTKPMediaLibraryVersion);
    const char *storage = getenv("TKP_STORAGE_DIRECTORY");
    CHECK(storage && files && files->start && files->perform && files->openReference && library && library->start && library->perform);
    CHECK(files->version == 1 && library->version == 1);
    CHECK(files->start("org.tunki.catalog-smoke", storage) == kTKPStatusSuccess);
    CHECK(library->start("org.tunki.catalog-smoke", storage, NULL) == kTKPStatusSuccess);
    TKPFileRequest grants = {.size=sizeof grants,.operation=kTKPFileOperationGrants};
    CHECK(files->perform(1,&grants,file_completion,NULL)==kTKPStatusSuccess);
    TKPMediaLibraryRequest query = {.size=sizeof query,.operation=kTKPMediaLibraryOperationCollections};
    CHECK(library->perform(2,&query,library_completion,NULL)==kTKPStatusSuccess);
    double deadline=pal->monotonicTime()+5;
    while ((!file_completed || !library_completed) && pal->monotonicTime()<deadline) pal->pumpEvents(0.05);
    CHECK(file_completed && file_result==kTKPAccessSuccess);
    CHECK(library_completed && library_result==kTKPAccessSuccess);
    library->stop();files->stop();
    return 0;
}
static int media_test(const TKPInterface *pal, const TKPMediaInterface *media) {
    TKPMediaFormat input = {.size = sizeof input, .mime = "audio/mp4a-latm", .sampleRate = 48000, .channels = 1, .bitRate = 64000};
    TKPCodecRef codec = NULL;
    CHECK(media->codecCreate(&input, true, NULL, kTKPSurfaceNone, &codec) == kTKPStatusSuccess);
    CHECK(media->codecStart(codec) == kTKPStatusSuccess);
    int fd = memfd_create("tkp-media-smoke", MFD_CLOEXEC);
    CHECK(fd >= 0);
    TKPMuxerRef muxer = NULL;
    CHECK(media->muxerCreate(fd, kTKPMediaMuxMP4, &muxer) == kTKPStatusSuccess);
    int16_t silence[1024] = {0};
    unsigned queued = 0, samples = 0;
    size_t track = 0;
    bool eos = false;
    double deadline = pal->monotonicTime() + 5;
    while (!eos && pal->monotonicTime() < deadline) {
        if (queued < 5) {
            TKPMediaPacket packet = {.size = sizeof packet, .data = silence, .length = sizeof silence, .presentationTime = queued * 21333};
            if (queued == 4) { packet.data = NULL; packet.length = 0; packet.flags = kTKPMediaEndOfStream; }
            TKPStatus status = media->codecQueue(codec, &packet);
            CHECK(status == kTKPStatusSuccess || status == kTKPStatusUnavailable);
            if (status == kTKPStatusSuccess) queued++;
        }
        TKPMediaPacket packet = {.size = sizeof packet};
        TKPStatus status = media->codecDequeue(codec, &packet);
        CHECK(status == kTKPStatusSuccess || status == kTKPStatusUnavailable);
        if (status == kTKPStatusSuccess) {
            if (packet.length && !(packet.flags & kTKPMediaCodecConfiguration)) {
                if (!samples) {
                    TKPMediaFormat output = {.size = sizeof output};
                    CHECK(media->codecFormat(codec, &output) == kTKPStatusSuccess && output.configuration[0].length > 0);
                    CHECK(media->muxerAddTrack(muxer, &output, &track) == kTKPStatusSuccess);
                    CHECK(media->muxerStart(muxer) == kTKPStatusSuccess);
                }
                CHECK(media->muxerWrite(muxer, track, &packet) == kTKPStatusSuccess);
                samples++;
            }
            eos = (packet.flags & kTKPMediaEndOfStream) != 0;
            CHECK(media->codecReleaseOutput(codec, packet.token, false) == kTKPStatusSuccess);
        }
        pal->pumpEvents(0.005);
    }
    CHECK(eos && samples);
    CHECK(media->muxerFinish(muxer) == kTKPStatusSuccess);
    media->muxerDestroy(muxer); media->codecDestroy(codec);
    off_t length = lseek(fd, 0, SEEK_END);
    CHECK(length > 0);
    TKPExtractorRef extractor = NULL;
    CHECK(media->extractorOpen(fd, 0, length, &extractor) == kTKPStatusSuccess);
    CHECK(media->extractorTrackCount(extractor) == 1);
    TKPMediaFormat extracted = {.size = sizeof extracted};
    CHECK(media->extractorTrackFormat(extractor, 0, &extracted) == kTKPStatusSuccess && extracted.sampleRate == 48000);
    CHECK(media->extractorSelectTrack(extractor, 0, true) == kTKPStatusSuccess);
    TKPMediaPacket packet = {.size = sizeof packet};
    CHECK(media->extractorRead(extractor, &track, &packet) == kTKPStatusSuccess && packet.length > 0);
    media->extractorDestroy(extractor); close(fd);
    return 0;
}
int SDL_main(int argc, char **argv) {
    (void)argc; (void)argv;
    const TKPInterface *pal = TKPGetInterface(kTKPVersion);
    CHECK(pal && !strcmp(pal->name, "android"));
    TKPHost host = {.size = sizeof host, .deliverEvent = event};
    CHECK(pal->initialize(&host) == kTKPStatusSuccess);
    TKPDisplayInfo display = {.size = sizeof display};
    CHECK(pal->displayCount() && pal->displayInfo(0, &display) == kTKPStatusSuccess);
    CHECK(display.scale > 0 && display.frame.size.width > 0);
    CHECK(pal->extension(kTKPWiFiExtension, 2));
    CHECK(pal->extension(kTKPBluetoothExtension, 2));
    CHECK(pal->extension(kTKPDesktopExtension, 1));
    CHECK(pal->extension(kTKPFilesExtension, 1));
    CHECK(catalog_test(pal) == 0);
    CHECK(pal->extension(kTKPPermissionsExtension, 1));
    const TKPStorageInterface *storage = pal->extension(kTKPStorageExtension, 1);
    CHECK(storage && storage->set("smoke", "test", "ok", 2) == kTKPStatusSuccess);
    char stored[3] = {0}; size_t storedLength = 0; bool found = false;
    CHECK(storage->get("smoke", "test", stored, sizeof stored, &storedLength, &found) == kTKPStatusSuccess && found && storedLength == 2 && !strcmp(stored, "ok"));
    CHECK(storage->remove("smoke", "test") == kTKPStatusSuccess);
    const TKPAudioInterface *audio = pal->extension(kTKPAudioExtension, 1);
    CHECK(audio);
    TKPAudioFormat format = {.size = sizeof format};
    CHECK(audio->preferredFormat(kTKPAudioOutput, &format) == kTKPStatusSuccess);
    TKPAudioStreamConfig config = {.size = sizeof config, .direction = kTKPAudioOutput, .format = format, .mode = kTKPAudioModeQueue};
    TKPAudioStreamRef stream = NULL;
    CHECK(audio->streamCreate(&config, &stream) == kTKPStatusSuccess);
    CHECK(audio->streamStart(stream) == kTKPStatusSuccess);
    audio->streamStop(stream); audio->streamDestroy(stream);
    const TKPMediaInterface *media = pal->extension(kTKPMediaExtension, 1);
    CHECK(media && media->codecCreate && media->extractorOpen && media->muxerCreate);
    CHECK(media_test(pal, media) == 0);
    TKPWindowConfig windowConfig = {.size = sizeof windowConfig, .title = "TKP Smoke", .frame = {{0, 0}, {320, 480}}};
    TKPWindowRef window = NULL;
    CHECK(pal->windowCreate(&windowConfig, &window) == kTKPStatusSuccess);
    TKPSurfaceKind kind;
    CHECK(pal->windowNativeSurface(window, &kind) && kind == kTKPSurfaceAndroid);
    pal->pumpEvents(0.05);
    pal->windowDestroy(window);
    pal->shutdown();
    __android_log_print(ANDROID_LOG_INFO, "TKPSmoke", "PASS");
    return 0;
}
