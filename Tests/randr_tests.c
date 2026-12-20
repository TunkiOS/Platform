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
    double deadline = pal->monotonicTime() + 5;
    while (finished != id && pal->monotonicTime() < deadline)
        pal->pumpEvents(0.05);
    CHECK(finished == id);
    fprintf(stderr, "request %llu operation %d result %d token %llu revision %llu\n", (unsigned long long)id,
            request->operation, result, (unsigned long long)token, (unsigned long long)revision);
    return result;
}
int main(int argc, char **argv) {
    CHECK(argc == 2 || (argc == 3 && !strcmp(argv[2], "--readonly")));
    bool readonly = argc == 3;
    TKPLibraryRef library;
    CHECK(TKPLibraryOpen(argv[1], kTKPVersion, &pal, &library) == kTKPStatusSuccess);
    TKPHost host = {.size = sizeof host, .deliverEvent = event};
    CHECK(pal->initialize(&host) == kTKPStatusSuccess);
    monitors = pal->extension(kTKPMonitorsExtension, kTKPMonitorsVersion);
    CHECK(monitors);
    pal->pumpEvents(0);
    const TKPMonitorSnapshot *before = snapshot();
    fprintf(stderr, "initial revision %llu\n", (unsigned long long)before->revision);
    if (readonly) {
        CHECK(before->count > 0);
        CHECK(!(before->capabilities & (kTKPMonitorCapabilityConfigureMode | kTKPMonitorCapabilityConfigurePosition |
            kTKPMonitorCapabilityConfigureScale | kTKPMonitorCapabilityConfigureRotation |
            kTKPMonitorCapabilityConfigurePrimary | kTKPMonitorCapabilityConfigureEnabled |
            kTKPMonitorCapabilityConfigureMirror | kTKPMonitorCapabilityTemporary | kTKPMonitorCapabilityPersistent)));
        const TKPMonitorInfo *item = &before->monitors[0];
        TKPMonitorConfiguration change = {.size = sizeof change, .monitor = item->identifier,
            .changes = kTKPMonitorCapabilityConfigurePosition, .position = {100, 100}};
        TKPMonitorRequest request = {.size = sizeof request, .operation = kTKPMonitorOperationTemporary,
            .revision = before->revision, .configurations = &change, .configurationCount = 1};
        CHECK(configure(&request) == kTKPMonitorResultUnsupported && !token);
        const TKPMonitorSnapshot *after = snapshot();
        const TKPMonitorInfo *actual = find(after, item->identifier);
        CHECK(actual && actual->bounds.origin.x == item->bounds.origin.x && actual->bounds.origin.y == item->bounds.origin.y);
        monitors->destroySnapshot(after);
        monitors->destroySnapshot(before);
        pal->shutdown();
        TKPLibraryClose(library);
        puts("Xwayland monitor discovery tests passed");
        return 0;
    }
    const TKPMonitorInfo *first = NULL, *second = NULL;
    for (size_t i = 0; i < before->count; ++i) {
        const TKPMonitorInfo *item = &before->monitors[i];
        fprintf(stderr, "%s %llu enabled=%d position=%.0f,%.0f capabilities=%x\n", item->name,
                (unsigned long long)item->identifier, item->enabled, item->bounds.origin.x, item->bounds.origin.y,
                item->capabilities);
        if (!item->enabled)
            continue;
        if (item->primary)
            first = item;
        else
            second = item;
    }
    CHECK(first && second && (second->capabilities & kTKPMonitorCapabilityTemporary));
    TKPMonitorID first_id = first->identifier, second_id = second->identifier;
    TKPPoint original = second->bounds.origin;
    TKPMonitorConfiguration change = {.size = sizeof change,
                                      .monitor = second_id,
                                      .changes = kTKPMonitorCapabilityConfigurePosition,
                                      .position = {0, first->bounds.size.height}};
    TKPMonitorRequest request = {.size = sizeof request,
                                 .operation = kTKPMonitorOperationValidate,
                                 .revision = before->revision,
                                 .configurations = &change,
                                 .configurationCount = 1};
    CHECK(configure(&request) == kTKPMonitorResultSuccess);
    CHECK(revision == before->revision);
    request.operation = kTKPMonitorOperationTemporary;
    request.confirmationDuration = 15;
    CHECK(configure(&request) == kTKPMonitorResultSuccess && token);
    uint64_t transaction = token;
    const TKPMonitorSnapshot *after = snapshot();
    CHECK(after->revision != before->revision && find(after, second_id) &&
          find(after, second_id)->bounds.origin.y == change.position.y && find(after, first_id));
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
    monitors->destroySnapshot(after);
    after = snapshot();
    change.changes = kTKPMonitorCapabilityConfigureEnabled;
    change.enabled = false;
    request = (TKPMonitorRequest){.size = sizeof request,
                                  .operation = kTKPMonitorOperationTemporary,
                                  .revision = after->revision,
                                  .configurations = &change,
                                  .configurationCount = 1,
                                  .confirmationDuration = 0.3};
    CHECK(configure(&request) == kTKPMonitorResultSuccess && token);
    monitors->destroySnapshot(after);
    after = snapshot();
    CHECK(find(after, second_id) && !find(after, second_id)->enabled);
    monitors->destroySnapshot(after);
    double deadline = pal->monotonicTime() + 1;
    while (pal->monotonicTime() < deadline)
        pal->pumpEvents(0.05);
    after = snapshot();
    CHECK(find(after, second_id) && find(after, second_id)->enabled);
    request.revision = after->revision;
    request.operation = kTKPMonitorOperationPersistent;
    CHECK(configure(&request) == kTKPMonitorResultUnsupported);
    // A temporary primary selection can be confirmed for the live session.
    change.changes = kTKPMonitorCapabilityConfigurePrimary;
    change.primary = true;
    request.operation = kTKPMonitorOperationTemporary;
    request.revision = after->revision;
    request.confirmationDuration = 15;
    CHECK(configure(&request) == kTKPMonitorResultSuccess && token);
    transaction = token;
    monitors->destroySnapshot(after);
    after = snapshot();
    CHECK(find(after, second_id)->primary && !find(after, first_id)->primary);
    request = (TKPMonitorRequest){.size = sizeof request,
                                  .operation = kTKPMonitorOperationConfirm,
                                  .revision = after->revision,
                                  .transaction = transaction};
    CHECK(configure(&request) == kTKPMonitorResultSuccess);
    monitors->destroySnapshot(after);
    after = snapshot();
    CHECK(find(after, second_id)->primary);
    // Select a different mode on the first connector, then roll it back.
    first = find(after, first_id);
    TKPMonitorModeID alternate = 0;
    for (size_t i = 0; i < first->modeCount; ++i) {
        if (first->modes[i].width == 800 && first->modes[i].height == 600) {
            alternate = first->modes[i].identifier;
            break;
        }
    }
    CHECK(alternate && alternate != first->currentMode);
    change =
        (TKPMonitorConfiguration){.size = sizeof change,
                                  .monitor = first_id,
                                  .changes = kTKPMonitorCapabilityConfigureMode | kTKPMonitorCapabilityConfigurePrimary,
                                  .mode = alternate,
                                  .primary = true};
    request = (TKPMonitorRequest){.size = sizeof request,
                                  .operation = kTKPMonitorOperationTemporary,
                                  .revision = after->revision,
                                  .configurations = &change,
                                  .configurationCount = 1};
    CHECK(configure(&request) == kTKPMonitorResultSuccess && token);
    transaction = token;
    monitors->destroySnapshot(after);
    after = snapshot();
    CHECK(find(after, first_id)->pixelWidth == 800 && find(after, first_id)->pixelHeight == 600 &&
          find(after, first_id)->primary);
    request = (TKPMonitorRequest){.size = sizeof request,
                                  .operation = kTKPMonitorOperationRollback,
                                  .revision = after->revision,
                                  .transaction = transaction};
    CHECK(configure(&request) == kTKPMonitorResultSuccess);
    monitors->destroySnapshot(after);
    after = snapshot();
    CHECK(find(after, first_id)->pixelWidth == 1024 && find(after, second_id)->primary);
    // Both dummy connectors can scan out the same framebuffer region independently.
    first = find(after, first_id);
    second = find(after, second_id);
    CHECK(second->capabilities & kTKPMonitorCapabilityConfigureMirror);
    alternate = 0;
    for (size_t i = 0; i < first->modeCount; ++i)
        if (first->modes[i].width == 800 && first->modes[i].height == 600) {
            alternate = first->modes[i].identifier;
            break;
        }
    CHECK(alternate);
    TKPMonitorConfiguration mirror[] = {
        {.size = sizeof(TKPMonitorConfiguration),
         .monitor = first_id,
         .changes = kTKPMonitorCapabilityConfigureMode,
         .mode = alternate},
        {.size = sizeof(TKPMonitorConfiguration),
         .monitor = second_id,
         .changes = kTKPMonitorCapabilityConfigureMirror,
         .mirrorSource = first_id},
    };
    request = (TKPMonitorRequest){.size = sizeof request,
                                  .operation = kTKPMonitorOperationTemporary,
                                  .revision = after->revision,
                                  .configurations = mirror,
                                  .configurationCount = 2};
    CHECK(configure(&request) == kTKPMonitorResultSuccess && token);
    transaction = token;
    monitors->destroySnapshot(after);
    after = snapshot();
    first = find(after, first_id);
    second = find(after, second_id);
    CHECK(first && second && (second->mirrorSource == first_id || first->mirrorSource == second_id));
    CHECK(first->bounds.origin.x == second->bounds.origin.x && first->bounds.origin.y == second->bounds.origin.y);
    request = (TKPMonitorRequest){.size = sizeof request,
                                  .operation = kTKPMonitorOperationRollback,
                                  .revision = after->revision,
                                  .transaction = transaction};
    CHECK(configure(&request) == kTKPMonitorResultSuccess);
    monitors->destroySnapshot(after);
    after = snapshot();
    CHECK(!find(after, first_id)->mirrorSource && !find(after, second_id)->mirrorSource);
    monitors->destroySnapshot(after);
    monitors->destroySnapshot(before);
    pal->shutdown();
    TKPLibraryClose(library);
    puts("RandR monitor configuration tests passed");
    return 0;
}
