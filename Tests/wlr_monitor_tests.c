#include "TKPLoader.h"
#include "TKPMonitors.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(test)                                                                                                    \
    do {                                                                                                               \
        if (!(test)) {                                                                                                 \
            fprintf(stderr, "FAIL %d: %s\n", __LINE__, #test);                                                         \
            exit(1);                                                                                                   \
        }                                                                                                              \
    } while (0)

static const TKPInterface *pal;
static const TKPMonitorsInterface *monitors;
static uint64_t finished, token, revision;
static TKPMonitorResult result;
static const TKPMonitorSnapshot *snapshot(void) {
    const TKPMonitorSnapshot *value = NULL;
    CHECK(monitors->copySnapshot(&value) == kTKPStatusSuccess);
    return value;
}
static const TKPMonitorInfo *find(const TKPMonitorSnapshot *value, TKPMonitorID id) {
    for (size_t i = 0; i < value->count; ++i)
        if (value->monitors[i].identifier == id)
            return &value->monitors[i];
    return NULL;
}
static void complete(void *context, uint64_t request, const TKPMonitorReply *reply) {
    (void)context;
    CHECK(reply->actual);
    finished = request;
    result = reply->result;
    token = reply->transaction;
    revision = reply->actual->revision;
}
static void event(void *context, const TKPEvent *value) {
    (void)context;
    (void)value;
}
static TKPMonitorResult configure(TKPMonitorRequest *request) {
    uint64_t id = finished + 1;
    CHECK(monitors->configure(id, request, complete, NULL) == kTKPStatusSuccess);
    double deadline = pal->monotonicTime() + 8;
    while (finished != id && pal->monotonicTime() < deadline)
        pal->pumpEvents(0.05);
    CHECK(finished == id);
    fprintf(stderr, "request %llu operation %d result %d token %llu revision %llu\n", (unsigned long long)id,
            request->operation, result, (unsigned long long)token, (unsigned long long)revision);
    return result;
}
int main(int argc, char **argv) {
    CHECK(argc == 2);
    TKPLibraryRef library;
    CHECK(TKPLibraryOpen(argv[1], kTKPVersion, &pal, &library) == kTKPStatusSuccess);
    TKPHost host = {.size = sizeof host, .deliverEvent = event};
    CHECK(pal->initialize(&host) == kTKPStatusSuccess);
    monitors = pal->extension(kTKPMonitorsExtension, kTKPMonitorsVersion);
    CHECK(monitors);
    pal->pumpEvents(0.1);
    const TKPMonitorSnapshot *before = snapshot();
    CHECK(before->count == 2);
    const TKPMonitorInfo *first = NULL, *second = NULL;
    for (size_t i = 0; i < before->count; ++i) {
        const TKPMonitorInfo *item = &before->monitors[i];
        fprintf(stderr, "%s %llu enabled=%d position=%.0f,%.0f capabilities=%x scale=%.2f\n", item->name,
                (unsigned long long)item->identifier, item->enabled, item->bounds.origin.x, item->bounds.origin.y,
                item->capabilities, item->scale);
        if (!strcmp(item->name, "HEADLESS-1"))
            first = item;
        if (!strcmp(item->name, "HEADLESS-2"))
            second = item;
    }
    CHECK(first && second && (second->capabilities & kTKPMonitorCapabilityTemporary));
    if (getenv("XDG_CURRENT_DESKTOP") && !strcmp(getenv("XDG_CURRENT_DESKTOP"), "Argon")) {
        // The Argon profile advertises only the operations currently honored
        // by neuswc. Exercise the same PAL profile against a real protocol server.
        CHECK(second->capabilities & kTKPMonitorCapabilityConfigureMode);
        CHECK(
            !(second->capabilities & (kTKPMonitorCapabilityConfigureScale | kTKPMonitorCapabilityConfigurePosition |
                                      kTKPMonitorCapabilityConfigureRotation | kTKPMonitorCapabilityConfigureEnabled)));
        TKPMonitorConfiguration change = {.size = sizeof change,
                                          .monitor = second->identifier,
                                          .changes = kTKPMonitorCapabilityConfigurePosition,
                                          .position = {0, 0}};
        TKPMonitorRequest request = {.size = sizeof request,
                                     .operation = kTKPMonitorOperationValidate,
                                     .revision = before->revision,
                                     .configurations = &change,
                                     .configurationCount = 1};
        CHECK(configure(&request) == kTKPMonitorResultUnsupported);
        change.changes = kTKPMonitorCapabilityConfigureMode;
        change.mode = second->currentMode;
        CHECK(configure(&request) == kTKPMonitorResultSuccess);
        monitors->destroySnapshot(before);
        pal->shutdown();
        TKPLibraryClose(library);
        puts("Argon monitor capability profile tests passed");
        return 0;
    }
    CHECK(second->capabilities & kTKPMonitorCapabilityConfigureScale);
    TKPMonitorID first_id = first->identifier, second_id = second->identifier;
    TKPPoint original = second->bounds.origin;
    TKPMonitorConfiguration change = {.size = sizeof change,
                                      .monitor = second_id,
                                      .changes = kTKPMonitorCapabilityConfigurePosition |
                                                 kTKPMonitorCapabilityConfigureScale |
                                                 kTKPMonitorCapabilityConfigureRotation,
                                      .position = {0, first->bounds.size.height},
                                      .scale = 1.25,
                                      .rotation = kTKPMonitorRotation90};
    TKPMonitorRequest request = {.size = sizeof request,
                                 .operation = kTKPMonitorOperationValidate,
                                 .revision = before->revision,
                                 .configurations = &change,
                                 .configurationCount = 1};
    CHECK(configure(&request) == kTKPMonitorResultSuccess);
    request.operation = kTKPMonitorOperationTemporary;
    request.confirmationDuration = 15;
    CHECK(configure(&request) == kTKPMonitorResultSuccess && token);
    uint64_t transaction = token;
    const TKPMonitorSnapshot *after = snapshot();
    CHECK(after->revision != before->revision && find(after, second_id) &&
          find(after, second_id)->bounds.origin.y == change.position.y && find(after, first_id));
    CHECK(find(after, second_id)->scale > 1 && find(after, second_id)->rotation == kTKPMonitorRotation90);
    request.revision = before->revision;
    CHECK(configure(&request) == kTKPMonitorResultStale);
    request = (TKPMonitorRequest){.size = sizeof request,
                                  .operation = kTKPMonitorOperationRollback,
                                  .revision = after->revision,
                                  .transaction = transaction};
    CHECK(configure(&request) == kTKPMonitorResultSuccess);
    monitors->destroySnapshot(after);
    after = snapshot();
    CHECK(find(after, second_id)->bounds.origin.x == original.x &&
          find(after, second_id)->bounds.origin.y == original.y);
    CHECK(find(after, second_id)->scale == second->scale && find(after, second_id)->rotation == second->rotation);
    change.changes = kTKPMonitorCapabilityConfigureEnabled;
    change.enabled = false;
    request = (TKPMonitorRequest){.size = sizeof request,
                                  .operation = kTKPMonitorOperationTemporary,
                                  .revision = after->revision,
                                  .configurations = &change,
                                  .configurationCount = 1,
                                  .confirmationDuration = 0.4};
    CHECK(configure(&request) == kTKPMonitorResultSuccess && token);
    monitors->destroySnapshot(after);
    after = snapshot();
    CHECK(find(after, second_id) && !find(after, second_id)->enabled);
    monitors->destroySnapshot(after);
    double deadline = pal->monotonicTime() + 1.5;
    while (pal->monotonicTime() < deadline)
        pal->pumpEvents(0.05);
    after = snapshot();
    CHECK(find(after, second_id) && find(after, second_id)->enabled);
    request.revision = after->revision;
    request.operation = kTKPMonitorOperationPersistent;
    CHECK(configure(&request) == kTKPMonitorResultUnsupported);
    change.changes = kTKPMonitorCapabilityConfigurePosition;
    change.position = (TKPPoint){0, first->bounds.size.height};
    request.operation = kTKPMonitorOperationTemporary;
    request.confirmationDuration = 15;
    CHECK(configure(&request) == kTKPMonitorResultSuccess && token);
    request = (TKPMonitorRequest){
        .size = sizeof request, .operation = kTKPMonitorOperationConfirm, .revision = revision, .transaction = token};
    CHECK(configure(&request) == kTKPMonitorResultSuccess);
    monitors->destroySnapshot(after);
    after = snapshot();
    CHECK(find(after, second_id)->bounds.origin.y == change.position.y);
    change.position = original;
    request = (TKPMonitorRequest){.size = sizeof request,
                                  .operation = kTKPMonitorOperationTemporary,
                                  .revision = after->revision,
                                  .configurations = &change,
                                  .configurationCount = 1};
    CHECK(configure(&request) == kTKPMonitorResultSuccess && token);
    request = (TKPMonitorRequest){
        .size = sizeof request, .operation = kTKPMonitorOperationConfirm, .revision = revision, .transaction = token};
    CHECK(configure(&request) == kTKPMonitorResultSuccess);
    monitors->destroySnapshot(after);
    monitors->destroySnapshot(before);
    pal->shutdown();
    TKPLibraryClose(library);
    puts("Wayland output management tests passed");
    return 0;
}
