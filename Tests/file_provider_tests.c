#define _POSIX_C_SOURCE 200809L
#include "TKPLoader.h"
#include "TKPFiles.h"
#include "TKPMediaLibrary.h"
#include "TKPDesktop.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(condition) do { if (!(condition)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); exit(1); } } while (0)
static bool complete;
static TKPAccessResult outcome;
static char *grant, *url;
static size_t count;
static void deliver(void *context, const TKPEvent *event) { (void)context; (void)event; }
static void files_reply(void *context, uint64_t request, const TKPFileReply *reply) {
    (void)context; (void)request;
    outcome = reply->result;
    count = reply->itemCount;
    if (count && !grant) {
        CHECK(reply->items[0].reference.grant && reply->items[0].reference.url);
        grant = strdup(reply->items[0].reference.grant);
        url = strdup(reply->items[0].reference.url);
    }
    complete = true;
}
static void media_reply(void *context, uint64_t request, const TKPMediaLibraryReply *reply) {
    (void)context; (void)request;
    outcome = reply->result;
    count = reply->assetCount;
    complete = true;
}
static void wait_reply(const TKPInterface *core) {
    double deadline = core->monotonicTime() + 8;
    while (!complete && core->monotonicTime() < deadline) core->pumpEvents(0.05);
    CHECK(complete);
    complete = false;
}

int main(int argc, char **argv) {
    CHECK(argc == 4);
    bool guest = !strcmp(argv[3], "guest");
    const TKPInterface *core = NULL;
    TKPLibraryRef handle = NULL;
    CHECK(TKPLibraryOpen(argv[1], kTKPVersion, &core, &handle) == kTKPStatusSuccess);
    TKPHost host = {.size=sizeof host,.deliverEvent=deliver};
    CHECK(core->initialize(&host) == kTKPStatusSuccess);
    const TKPFilesInterface *files=core->extension(kTKPFilesExtension,kTKPFilesVersion);
    const TKPMediaLibraryInterface *media=core->extension(kTKPMediaLibraryExtension,kTKPMediaLibraryVersion);
    const TKPDesktopInterface *desktop=core->extension(kTKPDesktopExtension,kTKPDesktopVersion);
    CHECK(files && files->pick && files->start && files->perform && media && media->perform);
    CHECK(files->start("org.tunki.file-provider-test",argv[2])==kTKPStatusSuccess);
    CHECK(media->start("org.tunki.file-provider-test",argv[2],NULL)==kTKPStatusSuccess);
    CHECK(desktop && desktop->openURL && desktop->openURL("https://example.invalid/pal") == kTKPStatusSuccess);
    TKPFilePickerRequest picker={.size=sizeof picker,.kind=kTKPFilePickerDirectory,.title="root",.access=kTKPFileAccessRead|kTKPFileAccessWrite};
    CHECK(files->pick(1,&picker,files_reply,NULL)==kTKPStatusSuccess);
    wait_reply(core);
    CHECK(outcome==kTKPAccessSuccess && count==1 && grant && url);
    TKPFileReference root={.size=sizeof root,.grant=grant,.url=url};
    TKPFileRequest retain={.size=sizeof retain,.operation=kTKPFileOperationRetain,.source=&root};
    CHECK(files->perform(2,&retain,files_reply,NULL)==kTKPStatusSuccess);
    wait_reply(core); CHECK(outcome==kTKPAccessSuccess);
    char path[4096];
    CHECK(snprintf(path,sizeof path,"%s/photo.png",url)>0);
    TKPFileReference photo={.size=sizeof photo,.grant=grant,.url=path};
    TKPFileDescriptor file={.size=sizeof file};
    CHECK(files->openReference(&photo,kTKPFileRead,&file)==kTKPStatusSuccess);
    CHECK(file.length>0 && file.seekable); close(file.descriptor);
    TKPMediaLibraryRequest add={.size=sizeof add,.operation=kTKPMediaLibraryOperationAddRoot,.file=&root};
    CHECK(media->perform(3,&add,media_reply,NULL)==kTKPStatusSuccess);
    wait_reply(core); CHECK(outcome==kTKPAccessSuccess);
    TKPMediaLibraryRequest query={.size=sizeof query,.operation=kTKPMediaLibraryOperationAssets};
    TKPMediaQuery filter={.size=sizeof filter,.search="photo",.limit=32};
    query.query=&filter;
    CHECK(media->perform(4,&query,media_reply,NULL)==kTKPStatusSuccess);
    wait_reply(core); CHECK(outcome==kTKPAccessSuccess && count>=1);
    picker.title="cancel";
    CHECK(files->pick(5,&picker,files_reply,NULL)==kTKPStatusSuccess);
    wait_reply(core); CHECK(outcome==kTKPAccessCanceled && count==0);
    picker.title="deny";
    CHECK(files->pick(6,&picker,files_reply,NULL)==kTKPStatusSuccess);
    wait_reply(core); CHECK(outcome==(guest?kTKPAccessUnavailable:kTKPAccessDenied) && count==0);
    TKPFileRequest release={.size=sizeof release,.operation=kTKPFileOperationRelease,.source=&root};
    CHECK(files->perform(7,&release,files_reply,NULL)==kTKPStatusSuccess);
    wait_reply(core); CHECK(outcome==kTKPAccessSuccess);
    CHECK(files->openReference(&photo,kTKPFileRead,&file)!=kTKPStatusSuccess);
    CHECK(media->perform(8,&query,media_reply,NULL)==kTKPStatusSuccess);
    wait_reply(core); CHECK(outcome==kTKPAccessSuccess && count==0);
    free(grant); free(url);
    media->stop(); files->stop();
    core->shutdown(); TKPLibraryClose(handle);
    puts("native file provider test passed");
    return 0;
}
