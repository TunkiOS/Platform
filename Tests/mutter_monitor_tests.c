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
    CHECK(argc == 2 || (argc == 3 && (!strcmp(argv[2], "--denied") || !strcmp(argv[2], "--x11") || !strcmp(argv[2], "--mirror"))));
    bool mirror = argc == 3 && !strcmp(argv[2], "--mirror");
    bool denied = argc == 3 && !strcmp(argv[2], "--denied");
    bool x11 = argc == 3 && !strcmp(argv[2], "--x11");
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
        if (!strcmp(item->name, x11 ? "DUMMY0" : "Meta-0"))
            first = item;
        if (!strcmp(item->name, x11 ? "DUMMY1" : "Meta-1"))
            second = item;
    }
    CHECK(first && second);
    if (mirror) {
        CHECK(second->capabilities & kTKPMonitorCapabilityConfigureMirror);
        TKPMonitorConfiguration change = {.size = sizeof change, .monitor = second->identifier,
            .changes = kTKPMonitorCapabilityConfigureMirror, .mirrorSource = first->identifier};
        TKPMonitorRequest request = {.size = sizeof request, .operation = kTKPMonitorOperationValidate,
            .revision = before->revision, .configurations = &change, .configurationCount = 1};
        CHECK(configure(&request) == kTKPMonitorResultSuccess);
        request.operation = kTKPMonitorOperationTemporary;
        CHECK(configure(&request) == kTKPMonitorResultSuccess && token);
        uint64_t transaction = token;
        const TKPMonitorSnapshot *after = snapshot();
        const TKPMonitorInfo *actual = find(after, second->identifier);
        CHECK(actual && actual->mirrorSource == first->identifier && actual->bounds.origin.x == first->bounds.origin.x);
        request = (TKPMonitorRequest){.size = sizeof request, .operation = kTKPMonitorOperationRollback,
            .revision = after->revision, .transaction = transaction};
        CHECK(configure(&request) == kTKPMonitorResultSuccess);
        monitors->destroySnapshot(after);
        after = snapshot();
        actual = find(after, second->identifier);
        CHECK(actual && !actual->mirrorSource && actual->bounds.origin.x == second->bounds.origin.x);
        monitors->destroySnapshot(after);
        monitors->destroySnapshot(before);
        pal->shutdown();
        TKPLibraryClose(library);
        puts("Mutter mirrored monitor configuration tests passed");
        return 0;
    }
    if (denied) {
        CHECK(!(before->capabilities & kTKPMonitorCapabilityTemporary));
        TKPMonitorConfiguration change = {.size = sizeof change,
                                          .monitor = second->identifier,
                                          .changes = kTKPMonitorCapabilityConfigurePosition,
                                          .position = {0, first->bounds.size.height}};
        TKPMonitorRequest request = {.size = sizeof request,
                                     .operation = kTKPMonitorOperationTemporary,
                                     .revision = before->revision,
                                     .configurations = &change,
                                     .configurationCount = 1};
        CHECK(configure(&request) == kTKPMonitorResultDenied);
        const TKPMonitorSnapshot *actual = snapshot();
        CHECK(actual->revision == before->revision &&
              find(actual, second->identifier)->bounds.origin.x == second->bounds.origin.x);
        monitors->destroySnapshot(actual);
        monitors->destroySnapshot(before);
        pal->shutdown();
        TKPLibraryClose(library);
        puts("Mutter policy denial test passed");
        return 0;
    }
    CHECK(second->capabilities & kTKPMonitorCapabilityTemporary);
    CHECK(second->capabilities & kTKPMonitorCapabilityPersistent);
    TKPMonitorID first_id = first->identifier, second_id = second->identifier;
    TKPPoint original = second->bounds.origin;
    TKPMonitorConfiguration change = {.size = sizeof change,
                                      .monitor = second_id,
                                      .changes = kTKPMonitorCapabilityConfigurePosition |
                                                 kTKPMonitorCapabilityConfigurePrimary,
                                      .position = {0, first->bounds.size.height},
                                      .scale = 1,
                                      .primary = true};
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
    CHECK(find(after, second_id)->primary && !find(after, first_id)->primary);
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
    request.operation = kTKPMonitorOperationValidate;
    change.changes = kTKPMonitorCapabilityConfigureScale;
    change.scale = 1.25;
    CHECK(configure(&request) == kTKPMonitorResultInvalid);
    // Confirm a temporary arrangement for the current compositor session.
    change.changes = kTKPMonitorCapabilityConfigurePosition | kTKPMonitorCapabilityConfigurePrimary;
    change.position = (TKPPoint){0, first->bounds.size.height};
    change.primary = true;
    request.operation = kTKPMonitorOperationTemporary;
    request.confirmationDuration = 5;
    request.revision = revision;
    CHECK(configure(&request) == kTKPMonitorResultSuccess && token);
    transaction = token;
    request = (TKPMonitorRequest){.size = sizeof request,
                                  .operation = kTKPMonitorOperationConfirm,
                                  .revision = revision,
                                  .transaction = transaction};
    CHECK(configure(&request) == kTKPMonitorResultSuccess);
    monitors->destroySnapshot(after);
    after = snapshot();
    CHECK(find(after, second_id)->primary);
    // The native persistent method is subject to Mutter's own confirmation policy.
    change = (TKPMonitorConfiguration){.size = sizeof change,
                                       .monitor = second_id,
                                       .changes = kTKPMonitorCapabilityConfigurePosition,
                                       .position = original};
    TKPMonitorConfiguration persistent[] = {change,
                                            {.size = sizeof(TKPMonitorConfiguration),
                                             .monitor = first_id,
                                             .changes = kTKPMonitorCapabilityConfigurePrimary,
                                             .primary = true}};
    request = (TKPMonitorRequest){.size = sizeof request,
                                  .operation = kTKPMonitorOperationPersistent,
                                  .revision = after->revision,
                                  .configurations = persistent,
                                  .configurationCount = 2};
    CHECK(configure(&request) == kTKPMonitorResultSuccess);
    monitors->destroySnapshot(after);
    after = snapshot();
    CHECK(find(after, first_id)->primary && find(after, second_id)->bounds.origin.x == original.x);
    monitors->destroySnapshot(after);
    monitors->destroySnapshot(before);
    pal->shutdown();
    TKPLibraryClose(library);
    puts("Mutter monitor configuration tests passed");
    return 0;
}
