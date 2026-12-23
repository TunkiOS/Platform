#define _GNU_SOURCE
#include <stdio.h>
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
#include "TKPMonitors.h"
#include "TKPScenes.h"
#include "TKPWindowing.h"
#include "TKPDisplay.h"
#include <pthread.h>
#include <stdatomic.h>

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
static uint64_t scene_request, window_request;
static TKPStatus scene_status, window_status;
static void scene_finished(void *context,uint64_t request,TKPSceneRef scene,TKPStatus status){
    (void)context;(void)scene;scene_request=request;scene_status=status;
}
static void window_finished(void *context,uint64_t request,TKPWindowRef window,TKPStatus status){
    (void)context;(void)window;window_request=request;window_status=status;
}
static bool wait_window(const TKPInterface *pal,const TKPWindowingInterface *windowing,TKPWindowRef window,uint64_t request){
    double deadline=pal->monotonicTime()+12;
    TKPWindowInfo info={.size=sizeof info};
    while(pal->monotonicTime()<deadline){
        if(window_request==request&&window_status!=kTKPStatusSuccess)return false;
        if(windowing->info(window,&info)==kTKPStatusSuccess&&info.ready&&info.surfaceState==kTKPSurfaceStateReady&&
           (!request||window_request==request))return true;
        pal->pumpEvents(0.05);
    }
    return false;
}
static const TKPWindowingInterface *lease_interface;
static atomic_bool invalidated;
static void release_lease(void *context,TKPSurfaceLeaseRef lease){
    (void)context;lease_interface->releaseSurface(lease);invalidated=true;
}
static void draw_frame(void *context,double timestamp,double target){(void)timestamp;(void)target;(*(unsigned*)context)++;}
static uint64_t monitor_request;
static TKPMonitorResult monitor_result;
static void monitor_finished(void *context,uint64_t request,const TKPMonitorReply *reply){
    (void)context;
    monitor_request=request;
    monitor_result=reply->actual && !reply->transaction ? reply->result : kTKPMonitorResultFailed;
}
static int windowing_test(const TKPInterface *pal){
    const TKPMonitorsInterface *monitoring=pal->extension(kTKPMonitorsExtension,1);
    const TKPScenesInterface *scenes=pal->extension(kTKPScenesExtension,1);
    const TKPWindowingInterface *windowing=pal->extension(kTKPWindowingExtension,1);
    const TKPDisplayInterface *display=pal->extension(kTKPDisplayExtension,1);
    CHECK(monitoring&&scenes&&windowing&&display&&windowing->createInScene&&windowing->acquireSurface&&display->linkCreateForMonitor);
    TKPSceneHandler sh={.size=sizeof sh,.finished=scene_finished};
    TKPWindowingHandler wh={.size=sizeof wh,.finished=window_finished};
    CHECK(scenes->start(&sh)==kTKPStatusSuccess&&windowing->startSceneWindows(&wh)==kTKPStatusSuccess);
    TKPMonitorID external=0,primary=0;
    double deadline=pal->monotonicTime()+5;
    while(!external&&pal->monotonicTime()<deadline){
        const TKPMonitorSnapshot *snapshot=NULL;
        CHECK(monitoring->copySnapshot(&snapshot)==kTKPStatusSuccess);
        for(size_t i=0;i<snapshot->count;i++){
            const TKPMonitorInfo *m=&snapshot->monitors[i];
            if(m->primary)primary=m->identifier;
            if((m->capabilities&kTKPMonitorCapabilityPresentation)&&m->name&&!strcmp(m->name,"TKP smoke presentation"))external=m->identifier;
        }
        monitoring->destroySnapshot(snapshot);
        if(!external)pal->pumpEvents(0.05);
    }
    CHECK(primary&&external&&external!=primary);
    const TKPMonitorSnapshot *native_snapshot=NULL;
    CHECK(monitoring->copySnapshot(&native_snapshot)==kTKPStatusSuccess);
    CHECK(!(native_snapshot->capabilities&(kTKPMonitorCapabilityTemporary|kTKPMonitorCapabilityPersistent|
        kTKPMonitorCapabilityConfigureMode|kTKPMonitorCapabilityConfigurePosition|kTKPMonitorCapabilityConfigureScale|
        kTKPMonitorCapabilityConfigureRotation|kTKPMonitorCapabilityConfigurePrimary|
        kTKPMonitorCapabilityConfigureEnabled|kTKPMonitorCapabilityConfigureMirror)));
    TKPMonitorConfiguration native_change={.size=sizeof native_change,.monitor=external,
        .changes=kTKPMonitorCapabilityConfigurePosition,.position={100,100}};
    TKPMonitorRequest native_request={.size=sizeof native_request,.operation=kTKPMonitorOperationTemporary,
        .revision=native_snapshot->revision,.configurations=&native_change,.configurationCount=1};
    monitoring->destroySnapshot(native_snapshot);
    CHECK(monitoring->configure(1,&native_request,monitor_finished,NULL)==kTKPStatusSuccess);
    deadline=pal->monotonicTime()+5;
    while(monitor_request!=1&&pal->monotonicTime()<deadline)pal->pumpEvents(0.05);
    CHECK(monitor_request==1&&monitor_result==kTKPMonitorResultUnsupported);
    native_request.operation=kTKPMonitorOperationPersistent;
    CHECK(monitoring->configure(2,&native_request,monitor_finished,NULL)==kTKPStatusSuccess);
    deadline=pal->monotonicTime()+5;
    while(monitor_request!=2&&pal->monotonicTime()<deadline)pal->pumpEvents(0.05);
    CHECK(monitor_request==2&&monitor_result==kTKPMonitorResultUnsupported);
    TKPSceneConfiguration conf={.size=sizeof conf,.role=kTKPSceneRolePresentation,.monitor=external};
    TKPSceneRef presentation=NULL;
    CHECK(scenes->create(10,&conf,&presentation)==kTKPStatusSuccess);
    deadline=pal->monotonicTime()+5;
    while(scene_request!=10&&pal->monotonicTime()<deadline)pal->pumpEvents(0.05);
    CHECK(scene_request==10&&scene_status==kTKPStatusSuccess);
    TKPSceneWindowConfiguration config={.size=sizeof config,.scene=scenes->defaultScene(),.monitor=primary,
        .window={.size=sizeof(TKPWindowConfig),.title="Interactive",.frame={{0,0},{320,480}},.resizable=true}};
    TKPWindowRef first=NULL,second=NULL,presentation_window=NULL;
    CHECK(windowing->createInScene(11,&config,&first)==kTKPStatusSuccess&&wait_window(pal,windowing,first,11));
    config.parent=first;config.role=kTKPWindowRoleDialog;config.window.frame.size=(TKPSize){120,120};
    CHECK(windowing->createInScene(12,&config,&second)==kTKPStatusSuccess&&wait_window(pal,windowing,second,12));
    config.parent=NULL;config.role=kTKPWindowRoleNormal;config.scene=presentation;config.monitor=external;config.window.frame.size=(TKPSize){640,480};
    CHECK(windowing->createInScene(13,&config,&presentation_window)==kTKPStatusSuccess&&wait_window(pal,windowing,presentation_window,13));
    CHECK(pal->windowNativeSurface(first,NULL)!=pal->windowNativeSurface(second,NULL));
    CHECK(pal->windowNativeSurface(presentation_window,NULL)!=pal->windowNativeSurface(first,NULL));
    TKPWindowInfo before={.size=sizeof before};
    CHECK(windowing->info(presentation_window,&before)==kTKPStatusSuccess&&before.actualMonitor==external&&before.scene==presentation);
    unsigned frames=0;TKPDisplayLinkRef link=NULL;
    CHECK(display->linkCreateForMonitor(external,draw_frame,&frames,&link)==kTKPStatusSuccess&&display->linkIsValid(link));
    display->linkStart(link);
    uint32_t green=0xff00ff00,red=0xff0000ff;
    TKPPixelBuffer pixels={.size=sizeof pixels,.pixels=&green,.width=1,.height=1,.stride=4,.format=kTKPPixelRgba8};
    CHECK(display->present(first,&pixels)==kTKPStatusSuccess);
    CHECK(display->present(second,&pixels)==kTKPStatusSuccess);
    pixels.pixels=&red;CHECK(display->present(presentation_window,&pixels)==kTKPStatusSuccess);
    lease_interface=windowing;TKPNativeSurface surface={.size=sizeof surface};TKPSurfaceLeaseRef lease=NULL;
    CHECK(windowing->acquireSurface(presentation_window,release_lease,NULL,&surface,&lease)==kTKPStatusSuccess);
    deadline=pal->monotonicTime()+10;
    TKPSceneInfo info={.size=sizeof info};
    while(pal->monotonicTime()<deadline){
        pal->pumpEvents(0.05);
        if(scenes->info(presentation,&info)==kTKPStatusSuccess&&info.state==kTKPSceneStateDetached)break;
    }
    CHECK(invalidated&&info.state==kTKPSceneStateDetached&&!display->linkIsValid(link)&&frames>0);
    TKPWindowInfo after={.size=sizeof after};
    CHECK(windowing->info(presentation_window,&after)==kTKPStatusSuccess&&after.identifier==before.identifier&&!after.ready&&!after.actualMonitor);
    CHECK(windowing->info(first,&after)==kTKPStatusSuccess&&after.scene==scenes->defaultScene());
    display->linkDestroy(link);
    TKPMonitorID replacement=0;
    deadline=pal->monotonicTime()+5;
    while(!replacement&&pal->monotonicTime()<deadline){
        const TKPMonitorSnapshot *snapshot=NULL;
        CHECK(monitoring->copySnapshot(&snapshot)==kTKPStatusSuccess);
        for(size_t i=0;i<snapshot->count;i++){
            const TKPMonitorInfo *m=&snapshot->monitors[i];
            if(m->name&&!strcmp(m->name,"TKP smoke replacement"))replacement=m->identifier;
        }
        monitoring->destroySnapshot(snapshot);
        if(!replacement)pal->pumpEvents(0.05);
    }
    CHECK(replacement&&replacement!=external);
    CHECK(scenes->assignMonitor(15,presentation,replacement)==kTKPStatusSuccess);
    deadline=pal->monotonicTime()+5;
    while(pal->monotonicTime()<deadline){
        pal->pumpEvents(0.05);
        CHECK(windowing->info(presentation_window,&after)==kTKPStatusSuccess);
        if(scene_request==15&&after.ready&&after.surfaceState==kTKPSurfaceStateReady&&after.actualMonitor==replacement)break;
    }
    CHECK(scene_request==15&&scene_status==kTKPStatusSuccess&&after.ready&&after.surfaceState==kTKPSurfaceStateReady&&after.actualMonitor==replacement);
    CHECK(after.identifier==before.identifier&&after.surfaceGeneration!=before.surfaceGeneration);
    pixels.pixels=&green;CHECK(display->present(presentation_window,&pixels)==kTKPStatusSuccess);
    pal->windowDestroy(second);pal->windowDestroy(first);
    CHECK(scenes->destroy(14,presentation)==kTKPStatusSuccess);
    deadline=pal->monotonicTime()+4;while(scene_request!=14&&pal->monotonicTime()<deadline)pal->pumpEvents(0.05);
    CHECK(scene_request==14&&scene_status==kTKPStatusSuccess);
    windowing->stopSceneWindows();scenes->stop();
    return 0;
}
static void saw_controller(void *context, const TKPBluetoothController *controller) {
    *(int *)context += controller->name && controller->address && !*controller->address ? 1 : 100;
}
/* What holds with or without a radio, and without the permissions. */
static int classic_bluetooth_test(const TKPInterface *pal) {
    const TKPBluetoothInterface *bluetooth = pal->extension(kTKPBluetoothExtension, kTKPBluetoothVersion);
    const TKPBluetoothClassicInterface *classic = bluetooth->classic;
    CHECK(classic && classic->size == sizeof *classic && classic->setHandler && classic->controller && classic->devices);
    CHECK(classic->startInquiry && classic->pair && classic->findRecords && classic->openChannel && classic->listen);
    CHECK(!classic->setPowered && !classic->disconnect && !classic->cancelPairing && !classic->unpair && !classic->replyPairing);
    int seen = 0; TKPStatus status = classic->controller(saw_controller, &seen);
    CHECK(status == kTKPStatusSuccess ? seen == 1 : status == kTKPStatusUnavailable && !seen);
    CHECK(classic->controller(NULL, NULL) == kTKPStatusInvalid);
    /* Nothing that finishes later starts without a handler. */
    CHECK(classic->startInquiry() == kTKPStatusInvalid);
    CHECK(classic->pair(1, "11:22:33:44:55:66") == kTKPStatusInvalid);
    const TKPBluetoothClassicHandler handler = {.size = sizeof handler};
    classic->setHandler(&handler);
    CHECK(classic->openChannel(1, "11:22:33:44:55:66", kTKPBluetoothProtocolL2CAP, 0x1001, NULL, false) == kTKPStatusUnsupported);
    CHECK(classic->openChannel(1, "11:22:33:44:55:66", kTKPBluetoothProtocolRFCOMM, 3, NULL, false) == kTKPStatusUnsupported);
    CHECK(classic->openChannel(1, "11:22:33:44:55:66", kTKPBluetoothProtocolRFCOMM, 0, NULL, false) == kTKPStatusInvalid);
    CHECK(classic->pair(1, NULL) == kTKPStatusInvalid);
    CHECK(classic->unpublishRecord(99) == kTKPStatusInvalid);
    CHECK(classic->stopListening(kTKPBluetoothProtocolRFCOMM, 3) == kTKPStatusInvalid);
    classic->setHandler(NULL);
    return 0;
}
static unsigned refused;
static void read_nothing(void *context, uint64_t request, const char *device, TKPGATTAttributeID attribute, const uint8_t *value, size_t length, TKPGATTResult result) {
    (void)context; (void)request; (void)device; (void)attribute; (void)value; (void)length; (void)result; refused++;
}
/* The same for attribute instances and LE channels. No device is connected. */
static int instance_bluetooth_test(const TKPInterface *pal) {
    const TKPBluetoothInterface *bluetooth = pal->extension(kTKPBluetoothExtension, kTKPBluetoothVersion);
    const char *device = "11:22:33:44:55:66", *uuid = "2A37"; const uint8_t value = 1;
    const TKPGATTClientInterface *client = bluetooth->gattClient; CHECK(client && client->size == sizeof *client);
    CHECK(client->discoverServices(1, device, true) == kTKPStatusInvalid);
    const TKPGATTClientHandler heard = {.size = sizeof heard, .valueUpdated = read_nothing};
    client->setHandler(&heard);
    CHECK(client->discoverServices(1, NULL, true) == kTKPStatusInvalid);
    CHECK(client->discoverServices(1, device, true) == kTKPStatusUnavailable);
    CHECK(client->read(1, device, 0x10001, 0) == kTKPStatusUnavailable);
    CHECK(client->write(1, device, 0x10001, 0, NULL, 1, true) == kTKPStatusInvalid);
    client->setHandler(NULL); CHECK(!refused);

    const TKPGATTServerInterface *server = bluetooth->gattServer; CHECK(server && server->size == sizeof *server);
    const TKPGATTLocalCharacteristic characteristic = {.attribute = {.identifier = 2, .uuid = uuid, .permissions = kTKPGATTAttributeRead}, .properties = kTKPGATTRead};
    TKPGATTLocalService service = {.identifier = 1, .uuid = "180D", .primary = true, .characteristics = &characteristic, .characteristicCount = 1};
    CHECK(server->publish(1, &service) == kTKPStatusUnavailable);
    const TKPGATTServerHandler asked = {.size = sizeof asked};
    server->setHandler(&asked);
    CHECK(server->publish(1, NULL) == kTKPStatusInvalid);
    service.identifier = 2; TKPStatus status = server->publish(1, &service);
    CHECK(status == kTKPStatusInvalid || status == kTKPStatusUnavailable);
    CHECK(server->unpublish(1, 1) == kTKPStatusStale);
    CHECK(server->respond("1", 0, NULL, 0) == kTKPStatusStale);
    CHECK(server->notify(1, device, 2, &value, 1) == kTKPStatusStale);
    CHECK(server->canNotify(&device, 1, 2, 513) == kTKPStatusInvalid);
    server->setHandler(NULL);

    const TKPL2CAPInterface *channels = bluetooth->l2cap; CHECK(channels && channels->size == sizeof *channels);
    CHECK(channels->publish(1, false) == kTKPStatusUnavailable);
    const TKPL2CAPHandler opened = {.size = sizeof opened};
    channels->setHandler(&opened);
    CHECK(channels->open(1, device, 0) == kTKPStatusInvalid && channels->open(1, device, 0x100) == kTKPStatusInvalid);
    status = channels->unpublish(1, 0x80); CHECK(status == kTKPStatusInvalid || status == kTKPStatusUnavailable);
    channels->setHandler(NULL);
    return 0;
}
int TKPApplicationMain(int argc, char **argv) {
    (void)argc; (void)argv;
    const TKPInterface *pal = TKPGetInterface(kTKPVersion);
    CHECK(pal && !strcmp(pal->name, "android"));
    TKPHost host = {.size = sizeof host, .deliverEvent = event};
    CHECK(pal->initialize(&host) == kTKPStatusSuccess);
    TKPDisplayInfo display = {.size = sizeof display};
    CHECK(pal->displayCount() && pal->displayInfo(0, &display) == kTKPStatusSuccess);
    CHECK(display.scale > 0 && display.frame.size.width > 0);
    CHECK(pal->extension(kTKPWiFiExtension, 2));
    CHECK(pal->extension(kTKPBluetoothExtension, kTKPBluetoothVersion));
    CHECK(!pal->extension(kTKPBluetoothExtension, kTKPBluetoothVersion + 1));
    CHECK(classic_bluetooth_test(pal) == 0);
    CHECK(instance_bluetooth_test(pal) == 0);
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
    CHECK(windowing_test(pal)==0);
    TKPWindowConfig windowConfig = {.size = sizeof windowConfig, .title = "TKP Smoke", .frame = {{0, 0}, {320, 480}}};
    TKPWindowRef window = NULL;
    CHECK(pal->windowCreate(&windowConfig, &window) == kTKPStatusSuccess);
    TKPSurfaceKind kind;
    double windowDeadline=pal->monotonicTime()+8;
    while(!pal->windowNativeSurface(window,&kind)&&pal->monotonicTime()<windowDeadline)pal->pumpEvents(0.05);
    CHECK(pal->windowNativeSurface(window, &kind) && kind == kTKPSurfaceAndroid);
    pal->pumpEvents(0.05);
    pal->windowDestroy(window);
    pal->shutdown();
    __android_log_print(ANDROID_LOG_INFO, "TKPSmoke", "PASS");
    return 0;
}
