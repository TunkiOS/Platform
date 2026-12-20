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
    double deadline = pal->monotonicTime() + 15;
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
        if (!strcmp(item->name, "Virtual-0"))
            first = item;
        if (!strcmp(item->name, "Virtual-1"))
            second = item;
    }
    CHECK(first && second && (second->capabilities & kTKPMonitorCapabilityPersistent));
    CHECK(!(second->capabilities & kTKPMonitorCapabilityTemporary));
    TKPMonitorID firstId = first->identifier, secondId = second->identifier;
    TKPMonitorConfiguration change = {
        .size = sizeof change,
        .monitor = secondId,
        .changes = kTKPMonitorCapabilityConfigurePosition | kTKPMonitorCapabilityConfigurePrimary |
                   kTKPMonitorCapabilityConfigureScale | kTKPMonitorCapabilityConfigureRotation,
        .position = {0, first->bounds.size.height},
        .primary = true,
        .scale = 1.25,
        .rotation = kTKPMonitorRotation90};
    TKPMonitorRequest request = {.size = sizeof request,
                                 .operation = kTKPMonitorOperationValidate,
                                 .revision = before->revision,
                                 .configurations = &change,
                                 .configurationCount = 1};
    CHECK(configure(&request) == kTKPMonitorResultSuccess);
    request.operation = kTKPMonitorOperationTemporary;
    CHECK(configure(&request) == kTKPMonitorResultUnsupported);
    request.operation = kTKPMonitorOperationPersistent;
    CHECK(configure(&request) == kTKPMonitorResultSuccess && !token);
    const TKPMonitorSnapshot *after = snapshot();
    CHECK(after->revision != before->revision && find(after, firstId) && find(after, secondId));
    const TKPMonitorInfo *actual = find(after, secondId);
    fprintf(stderr, "actual %.0f,%.0f scale=%.2f rotation=%d primary=%d\n", actual->bounds.origin.x,
            actual->bounds.origin.y, actual->scale, actual->rotation, actual->primary);
    CHECK(actual->bounds.origin.x == change.position.x && actual->bounds.origin.y == change.position.y);
    CHECK(actual->scale == 1.25 && actual->rotation == kTKPMonitorRotation90 && actual->primary);
    request.revision = before->revision;
    CHECK(configure(&request) == kTKPMonitorResultStale);

    TKPMonitorConfiguration restore[] = {
        {.size = sizeof(TKPMonitorConfiguration),
         .monitor = secondId,
         .changes = change.changes,
         .position = second->bounds.origin,
         .primary = false,
         .scale = second->scale,
         .rotation = second->rotation},
        {.size = sizeof(TKPMonitorConfiguration),
         .monitor = firstId,
         .changes = kTKPMonitorCapabilityConfigurePrimary,
         .primary = true},
    };
    request = (TKPMonitorRequest){.size = sizeof request,
                                  .operation = kTKPMonitorOperationPersistent,
                                  .revision = after->revision,
                                  .configurations = restore,
                                  .configurationCount = 2};
    CHECK(configure(&request) == kTKPMonitorResultSuccess);
    monitors->destroySnapshot(after);
    after = snapshot();
    actual = find(after, secondId);
    CHECK(actual && actual->bounds.origin.x == second->bounds.origin.x &&
          actual->bounds.origin.y == second->bounds.origin.y);
    CHECK(actual->rotation == second->rotation && actual->scale == second->scale && find(after, firstId)->primary);
    TKPMonitorConfiguration mirror = {.size = sizeof mirror,
                                      .monitor = secondId,
                                      .changes = kTKPMonitorCapabilityConfigureMirror,
                                      .mirrorSource = firstId};
    request = (TKPMonitorRequest){.size = sizeof request,
                                  .operation = kTKPMonitorOperationPersistent,
                                  .revision = after->revision,
                                  .configurations = &mirror,
                                  .configurationCount = 1};
    CHECK(configure(&request) == kTKPMonitorResultSuccess);
    monitors->destroySnapshot(after);
    after = snapshot();
    actual = find(after, secondId);
    fprintf(stderr, "mirrored source=%llu position=%.0f,%.0f\n", (unsigned long long)actual->mirrorSource,
            actual->bounds.origin.x, actual->bounds.origin.y);
    CHECK(actual->mirrorSource == firstId);
    // KWin can mirror outputs with different aspect ratios through a centered
    // shared viewport. Rotate the destination and verify the actual geometry.
    mirror.changes |= kTKPMonitorCapabilityConfigureRotation;
    mirror.rotation = kTKPMonitorRotation90;
    request.revision = after->revision;
    CHECK(configure(&request) == kTKPMonitorResultSuccess);
    monitors->destroySnapshot(after);
    after = snapshot();
    actual = find(after, secondId);
    const TKPMonitorInfo *source = find(after, firstId);
    CHECK(actual->mirrorSource == firstId && actual->rotation == kTKPMonitorRotation90);
    CHECK(actual->bounds.size.width < source->bounds.size.width &&
          actual->bounds.size.height <= source->bounds.size.height);
    mirror.changes |= kTKPMonitorCapabilityConfigurePosition | kTKPMonitorCapabilityConfigureScale;
    mirror.mirrorSource = 0;
    mirror.position = second->bounds.origin;
    mirror.rotation = second->rotation;
    mirror.scale = second->scale;
    request.revision = after->revision;
    CHECK(configure(&request) == kTKPMonitorResultSuccess);
    monitors->destroySnapshot(after);
    after = snapshot();
    CHECK(find(after, secondId)->mirrorSource == 0);
    TKPMonitorConfiguration enable = {
        .size = sizeof enable, .monitor = secondId, .changes = kTKPMonitorCapabilityConfigureEnabled, .enabled = false};
    request.revision = after->revision;
    request.configurations = &enable;
    TKPMonitorResult disabled = configure(&request);
    monitors->destroySnapshot(after);
    after = snapshot();
    if (disabled == kTKPMonitorResultSuccess) {
        CHECK(find(after, secondId) && !find(after, secondId)->enabled);
        enable.enabled = true;
        request.revision = after->revision;
        CHECK(configure(&request) == kTKPMonitorResultSuccess);
        monitors->destroySnapshot(after);
        after = snapshot();
        CHECK(find(after, secondId) && find(after, secondId)->enabled);
    } else {
        // KWin can reject disabling a virtual output; rejected native changes
        // must preserve its actual state and identifier.
        CHECK(disabled == kTKPMonitorResultFailed || disabled == kTKPMonitorResultInvalid);
        CHECK(find(after, secondId) && find(after, secondId)->enabled);
    }
    monitors->destroySnapshot(after);
    monitors->destroySnapshot(before);
    pal->shutdown();
    TKPLibraryClose(library);
    puts("KScreen persistent monitor configuration tests passed");
    return 0;
}
