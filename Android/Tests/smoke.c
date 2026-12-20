#define _GNU_SOURCE
#include <stdio.h>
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
static char *selected_grant, *selected_url;
static const char *selected_name;
static bool capture_file;
static char *selected_asset;
static void file_completion(void *context, uint64_t request, const TKPFileReply *reply) {
    (void)context; file_result = reply->result;
    __android_log_print(ANDROID_LOG_INFO, "TKPSmoke", "files reply %llu result %d items %zu", (unsigned long long)request, reply->result, reply->itemCount);
    if (capture_file) {
        for (size_t i = 0; i < reply->itemCount; ++i) {
            const TKPFileInfo *item = &reply->items[i];
            __android_log_print(ANDROID_LOG_INFO, "TKPSmoke", "fixture item %s", item->name);
            if (selected_name && strcmp(item->name, selected_name)) continue;
            selected_grant = strdup(item->reference.grant);
            selected_url = strdup(item->reference.url);
            break;
        }
    }
    file_completed = true;
}
static void library_completion(void *context, uint64_t request, const TKPMediaLibraryReply *reply) {
    (void)context; library_result = reply->result;
    if (request == 9) {
        for (size_t i = 0; i < reply->assetCount; ++i) {
            const TKPMediaAsset *asset = &reply->assets[i];
            if (asset->identifier && !strncmp(asset->identifier,"grant:",6) && asset->file.name &&
                !strcmp(asset->file.name,"pal-smoke-photo.png")) {
                selected_asset = strdup(asset->identifier);
                break;
            }
        }
    }
    library_completed = true;
}
static bool wait_file(const TKPInterface *pal) {
    double deadline = pal->monotonicTime() + 8;
    while (!file_completed && pal->monotonicTime() < deadline) pal->pumpEvents(0.05);
    bool success = file_completed && file_result == kTKPAccessSuccess;
    file_completed = false;
    return success;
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
    file_completed = false;
    capture_file = true;
    TKPFilePickerRequest picker = {.size=sizeof picker,.kind=kTKPFilePickerDirectory,
        .access=kTKPFileAccessRead|kTKPFileAccessWrite};
    CHECK(files->pick(3,&picker,file_completion,NULL)==kTKPStatusSuccess);
    CHECK(wait_file(pal) && selected_grant && selected_url);
    TKPFileReference root = {.size=sizeof root,.grant=selected_grant,.url=selected_url};
    selected_grant = selected_url = NULL;
    selected_name = "pal-smoke-photo.png";
    TKPFileRequest list = {.size=sizeof list,.operation=kTKPFileOperationList,.source=&root};
    CHECK(files->perform(4,&list,file_completion,NULL)==kTKPStatusSuccess);
    CHECK(wait_file(pal) && selected_grant && selected_url);
    TKPFileReference photo = {.size=sizeof photo,.grant=selected_grant,.url=selected_url};
    TKPFileDescriptor file = {.size=sizeof file};
    CHECK(files->openReference(&photo,kTKPFileRead,&file)==kTKPStatusSuccess);
    unsigned char signature[8];
    CHECK(read(file.descriptor,signature,sizeof signature)==sizeof signature);
    CHECK(!memcmp(signature,"\x89PNG\r\n\x1a\n",8));
    close(file.descriptor);
    selected_grant = selected_url = NULL;
    selected_name = NULL;
    char name[64];
    snprintf(name,sizeof name,"pal-smoke-%ld.txt",(long)getpid());
    TKPFileRequest create = {.size=sizeof create,.operation=kTKPFileOperationCreateFile,
        .source=&root,.name=name,.mimeType="text/plain"};
    CHECK(files->perform(5,&create,file_completion,NULL)==kTKPStatusSuccess);
    CHECK(wait_file(pal) && selected_grant && selected_url);
    TKPFileReference document = {.size=sizeof document,.grant=selected_grant,.url=selected_url};
    CHECK(files->openReference(&document,kTKPFileWrite,&file)==kTKPStatusSuccess);
    CHECK(write(file.descriptor,"test",4)==4);
    close(file.descriptor);
    capture_file = false;
    TKPFileRequest remove = {.size=sizeof remove,.operation=kTKPFileOperationDelete,.source=&document};
    CHECK(files->perform(6,&remove,file_completion,NULL)==kTKPStatusSuccess && wait_file(pal));
    TKPFileRequest release = {.size=sizeof release,.operation=kTKPFileOperationRelease,.source=&root};
    CHECK(files->perform(7,&release,file_completion,NULL)==kTKPStatusSuccess && wait_file(pal));
    CHECK(files->openReference(&photo,kTKPFileRead,&file)!=kTKPStatusSuccess);
    free((void *)root.grant); free((void *)root.url);
    free((void *)photo.grant); free((void *)photo.url);
    free(selected_grant); free(selected_url);
    selected_grant = selected_url = NULL;
    capture_file = true;
    picker.kind = kTKPFilePickerPhoto;
    picker.access = kTKPFileAccessRead;
    CHECK(files->pick(8,&picker,file_completion,NULL)==kTKPStatusSuccess && wait_file(pal));
    CHECK(selected_grant && selected_url);
    TKPFileReference selected = {.size=sizeof selected,.grant=selected_grant,.url=selected_url};
    TKPMediaQuery filter = {.size=sizeof filter,.kinds=kTKPMediaKindPhoto,.search="pal-smoke-photo.png",.limit=32};
    TKPMediaLibraryRequest assets = {.size=sizeof assets,.operation=kTKPMediaLibraryOperationAssets,.query=&filter};
    library_completed = false;
    CHECK(library->perform(9,&assets,library_completion,NULL)==kTKPStatusSuccess);
    deadline=pal->monotonicTime()+8;
    while (!library_completed && pal->monotonicTime()<deadline) pal->pumpEvents(0.05);
    CHECK(library_completed && library_result==kTKPAccessSuccess && selected_asset);
    CHECK(library->open(selected_asset,kTKPFileRead,&file)==kTKPStatusSuccess);
    CHECK(read(file.descriptor,signature,sizeof signature)==sizeof signature && !memcmp(signature,"\x89PNG\r\n\x1a\n",8));
    close(file.descriptor);
    capture_file = false;
    release.source = &selected;
    CHECK(files->perform(10,&release,file_completion,NULL)==kTKPStatusSuccess && wait_file(pal));
    CHECK(library->open(selected_asset,kTKPFileRead,&file)!=kTKPStatusSuccess);
    free(selected_asset);
    free(selected_grant); free(selected_url);
    selected_asset = selected_grant = selected_url = NULL;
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
