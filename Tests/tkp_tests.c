/* Checks any platform implementation through its table: build it against the
 * library under test and run it. */
#include "TKP.h"
#include "TKPBluetooth.h"
#include "TKPDesktop.h"
#include "TKPDisplay.h"
#include "TKPLog.h"
#include "TKPNetwork.h"
#include "TKPPermissions.h"
#include "TKPStorage.h"
#include "TKPMIDI.h"
#include "TKPWiFi.h"
#include "TKPWindowing.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;
#define CHECK(condition) do { if (!(condition)) { printf("FAIL line %d: %s\n", __LINE__, #condition); failures++; } } while (0)

static int watched_ready;
static void on_ready(void *context, int descriptor, TKPWatchEvents events) {
    char byte;
    (void)context;
    if ((events & kTKPWatchReadable) && read(descriptor, &byte, 1) == 1) watched_ready++;
}

static int permission_reports;
static TKPPermission last_permission;
static TKPPermissionStatus last_permission_status;
static void on_permission(void *context, TKPPermission permission, TKPPermissionStatus status) {
    (void)context;
    permission_reports++;
    last_permission = permission;
    last_permission_status = status;
}


/* What the MIDI handler saw, and the endpoints a listing found. */
static int midi_received, midi_changes;
static int32_t midi_last_endpoint;
static uint8_t midi_last_data[512];
static size_t midi_last_length;
static void on_midi_received(void *context, int32_t endpoint, double timestamp, const uint8_t *data, size_t length) {
    (void)context; (void)timestamp;
    midi_received++;
    midi_last_endpoint = endpoint;
    midi_last_length = length < sizeof midi_last_data ? length : sizeof midi_last_data;
    memcpy(midi_last_data, data, midi_last_length);
}
static void on_midi_changed(void *context) { (void)context; midi_changes++; }
typedef struct midi_listing {
    int32_t wanted;
    int total;
    bool found, virtual_endpoint;
    TKPMIDIDirection direction;
} midi_listing;
static void on_midi_endpoint(void *context, const TKPMIDIEndpointInfo *info) {
    midi_listing *listing = context;
    listing->total++;
    if (info->endpoint == 0 || !info->name) listing->total += 1000000;
    if (info->endpoint == listing->wanted) {
        listing->found = true;
        listing->direction = info->direction;
        listing->virtual_endpoint = info->virtualEndpoint;
    }
}
static midi_listing midi_list(const TKPMIDIInterface *midi, int32_t wanted) {
    midi_listing listing = { .wanted = wanted };
    midi->enumerate(on_midi_endpoint, &listing);
    return listing;
}

/* The records the POSIX library's log capture hook delivered. */
typedef void (*LogCapture)(void *context, const char *subsystem, const char *category, TKPLogType type, const char *message);
void TKPPosixSetLogCapture(LogCapture capture, void *context);
static struct { char subsystem[32], category[32], message[64]; bool has_subsystem, has_category; TKPLogType type; } records[8];
static int record_count;
static void on_log(void *context, const char *subsystem, const char *category, TKPLogType type, const char *message) {
    (void)context;
    if (record_count >= 8) return;
    snprintf(records[record_count].subsystem, sizeof records[0].subsystem, "%s", subsystem ? subsystem : "");
    snprintf(records[record_count].category, sizeof records[0].category, "%s", category ? category : "");
    snprintf(records[record_count].message, sizeof records[0].message, "%s", message);
    records[record_count].has_subsystem = subsystem != NULL;
    records[record_count].has_category = category != NULL;
    records[record_count].type = type;
    record_count++;
}

static int events, resized, redraws, wakes, fired;
/* The events delivered, in order, so a test can look at what a turn produced. */
static TKPEvent seen[64];
static char seen_text[64][32];
static int seen_count;
static void deliver(void *context, const TKPEvent *event) {
    (void)context;
    events++;
    if (seen_count < 64) {
        seen[seen_count] = *event;
        seen_text[seen_count][0] = 0;
        const char *text = event->type == kTKPEventKey ? event->u.key.characters : event->type == kTKPEventText ? event->u.text.text : event->type == kTKPEventOpenURL ? event->u.openURL.url : NULL;
        if (text) { strncpy(seen_text[seen_count], text, 31); seen_text[seen_count][31] = 0; }
        seen_count++;
    }
    if (event->type == kTKPEventWindowResized) resized++;
    if (event->type == kTKPEventWindowRedraw) redraws++;
    if (event->type == kTKPEventWake) wakes++;
}
static void tick(void *context) { (void)context; fired++; }
static int frames;
static double last_target;
static void on_frame(void *context, double timestamp, double target) { (void)context; frames++; last_target = target; (void)timestamp; }

static int posted;
static void on_post(void *context) { posted += *(int *)context; }
static const TKPInterface *loop_platform;
static void on_stop(void *context) { (void)context; loop_platform->stop(); }
static void *other_thread(void *argument) {
    static int one = 1;
    loop_platform->postCallback(on_post, &one);
    loop_platform->postCallback(on_stop, NULL);
    return argument;
}
static int keys_seen;
static bool count_key(void *context, const char *key) { (void)context; (void)key; keys_seen++; return true; }

int main(void) {
    CHECK(TKPGetInterface(0) == NULL);
    const TKPInterface *platform = TKPGetInterface(kTKPVersion);
    CHECK(platform && platform->version == kTKPVersion && platform->size >= sizeof(TKPInterface));
    if (!platform) return 1;
    CHECK(TKPGetInterface(kTKPVersion + 5) == platform);

    TKPHost host = { sizeof host, NULL, deliver };
    CHECK(platform->initialize(&host) == kTKPStatusSuccess);

    double t0 = platform->monotonicTime();
    CHECK(platform->monotonicTime() >= t0);

    /* An empty loop returns after its timeout with nothing delivered. */
    CHECK(platform->pumpEvents(0.01) == 0);
    CHECK(platform->monotonicTime() - t0 >= 0.009);

    /* Windows: frame changes become events. */
    TKPWindowRef window = NULL;
    TKPWindowConfig config = { sizeof config, "title", { { 10, 20 }, { 300, 200 } }, true, false };
    CHECK(platform->windowCreate(&config, &window) == kTKPStatusSuccess && window);
    TKPRect frame = platform->windowGetFrame(window);
    CHECK(frame.origin.x == 10 && frame.size.height == 200);
    platform->windowSetFrame(window, (TKPRect){ { 10, 20 }, { 400, 250 } });
    platform->windowRequestRedraw(window);
    CHECK(platform->pumpEvents(0) == 2 && resized == 1 && redraws == 1);
    platform->windowSetTitle(window, "changed");
    TKPSurfaceKind kind = kTKPSurfaceX11;
    CHECK(platform->windowNativeSurface(window, &kind) == NULL && kind == kTKPSurfaceNone);
    platform->windowDestroy(window);

    /* Timers fire once, or repeat until cancelled. */
    TKPTimerRef once = NULL, again = NULL;
    CHECK(platform->timerCreate(0.01, false, tick, NULL, &once) == kTKPStatusSuccess);
    CHECK(platform->pumpEvents(0.2) >= 1 && fired == 1);
    CHECK(platform->pumpEvents(0.03) == 0 && fired == 1);
    CHECK(platform->timerCreate(0.01, true, tick, NULL, &again) == kTKPStatusSuccess);
    platform->pumpEvents(0.05);
    platform->pumpEvents(0.05);
    CHECK(fired >= 3);
    platform->timerCancel(again);
    int before = fired;
    platform->pumpEvents(0.05);
    CHECK(fired == before);

    /* wake ends a wait early. */
    platform->wake();
    CHECK(platform->pumpEvents(-1) == 1 && wakes == 1);

    /* The clipboard holds text. */
    CHECK(platform->clipboardCopyText() == NULL);
    CHECK(platform->clipboardSetText("héllo") == kTKPStatusSuccess);
    char *text = platform->clipboardCopyText();
    CHECK(text && strcmp(text, "héllo") == 0);
    platform->free(text);
    CHECK(platform->clipboardSetText(NULL) == kTKPStatusInvalid);

    TKPDisplayInfo info = { .size = sizeof info };
    CHECK(platform->displayCount() >= 1 && platform->displayInfo(0, &info) == kTKPStatusSuccess && info.scale > 0);
    CHECK(platform->displayInfo(99, &info) == kTKPStatusInvalid);

    /* Entropy and logging. */
    unsigned char random_a[16] = { 0 }, random_b[16] = { 0 };
    CHECK(platform->randomBytes(random_a, 16) == kTKPStatusSuccess && platform->randomBytes(random_b, 16) == kTKPStatusSuccess);
    CHECK(memcmp(random_a, random_b, 16) != 0);
    CHECK(platform->randomBytes(NULL, 4) == kTKPStatusInvalid && platform->randomBytes(NULL, 0) == kTKPStatusSuccess);
    platform->log(kTKPLogDebug, "tests", "log works");

    /* The log extension: logs by subsystem and category, and records a test can capture. */
    const TKPLogInterface *logging = platform->extension(kTKPLogExtension, kTKPLogVersion);
    CHECK(logging != NULL && logging->size >= sizeof(TKPLogInterface) && logging->version == kTKPLogVersion);
    CHECK(platform->extension(kTKPLogExtension, 0) == NULL);
    if (logging) {
        TKPLogRef log = NULL, plain = NULL;
        CHECK(logging->create("org.tunki.tests", "capture", NULL) == kTKPStatusInvalid);
        CHECK(logging->create("org.tunki.tests", "capture", &log) == kTKPStatusSuccess && log);
        CHECK(logging->create(NULL, NULL, &plain) == kTKPStatusSuccess && plain);
        CHECK(logging->isEnabled(log, kTKPLogTypeError) && logging->isEnabled(log, kTKPLogTypeFault));
        CHECK(!logging->isEnabled(log, (TKPLogType)99));

        TKPPosixSetLogCapture(on_log, NULL);
        CHECK(logging->isEnabled(log, kTKPLogTypeDebug));
        logging->write(log, kTKPLogTypeDefault, "one");
        logging->write(log, kTKPLogTypeInfo, "two");
        logging->write(log, kTKPLogTypeDebug, "three");
        logging->write(log, kTKPLogTypeError, "four h\xc3\xa9");
        logging->write(log, kTKPLogTypeFault, "five");
        logging->write(plain, kTKPLogTypeInfo, "plain");
        logging->write(NULL, kTKPLogTypeDefault, "default log");
        logging->write(log, kTKPLogTypeInfo, NULL);
        logging->write(log, (TKPLogType)99, "bad type");
        TKPPosixSetLogCapture(NULL, NULL);
        logging->write(log, kTKPLogTypeFault, "after capture ended");

        CHECK(record_count == 7);
        if (record_count == 7) {
            CHECK(strcmp(records[0].subsystem, "org.tunki.tests") == 0 && strcmp(records[0].category, "capture") == 0);
            CHECK(strcmp(records[0].message, "one") == 0 && records[0].type == kTKPLogTypeDefault);
            CHECK(records[1].type == kTKPLogTypeInfo && records[2].type == kTKPLogTypeDebug);
            CHECK(records[3].type == kTKPLogTypeError && strcmp(records[3].message, "four h\xc3\xa9") == 0);
            CHECK(records[4].type == kTKPLogTypeFault && strcmp(records[4].message, "five") == 0);
            CHECK(!records[5].has_subsystem && !records[5].has_category && strcmp(records[5].message, "plain") == 0);
            CHECK(!records[6].has_subsystem && strcmp(records[6].message, "default log") == 0);
        }
        /* Types have the Darwin log's values, so a record passes through unchanged. */
        CHECK(kTKPLogTypeDefault == 0 && kTKPLogTypeInfo == 1 && kTKPLogTypeDebug == 2 && kTKPLogTypeError == 0x10 && kTKPLogTypeFault == 0x11);
        logging->destroy(log);
        logging->destroy(plain);
        logging->destroy(NULL);
    }
    CHECK(platform->implementationVersion && platform->implementationVersion[0]);

    /* Work posted from another thread runs on the loop's thread, and stop ends run. */
    loop_platform = platform;
    int local = 5;
    CHECK(platform->postCallback(on_post, &local) == kTKPStatusSuccess && platform->postCallback(NULL, NULL) == kTKPStatusInvalid);
    CHECK(platform->pumpEvents(0) == 1 && posted == 5);
    pthread_t thread;
    pthread_create(&thread, NULL, other_thread, NULL);
    platform->run();
    pthread_join(thread, NULL);
    CHECK(posted == 6);

    /* Extensions are found by name; an absent one is null. */
    CHECK(platform->extension("no-such-extension", 1) == NULL);
    CHECK(platform->extension(kTKPDisplayExtension, 0) == NULL);
    const TKPDisplayInterface *display = platform->extension(kTKPDisplayExtension, kTKPDisplayVersion);
    CHECK(display && display->version == kTKPDisplayVersion);
    /* Bluetooth and Wi-Fi tables, when present, name their version. */
    const TKPBluetoothInterface *bluetooth = platform->extension(kTKPBluetoothExtension, kTKPBluetoothVersion);
    CHECK(!bluetooth || bluetooth->version == kTKPBluetoothVersion);
    if (bluetooth && bluetooth->size >= offsetof(TKPBluetoothInterface, classic) + sizeof bluetooth->classic && bluetooth->classic) {
        CHECK(bluetooth->classic->size >= sizeof bluetooth->classic->size && bluetooth->classic->setHandler);
    }
    const TKPWiFiInterface *wifi = platform->extension(kTKPWiFiExtension, kTKPWiFiVersion);
    CHECK(!wifi || wifi->version == kTKPWiFiVersion);
    const TKPMIDIInterface *midi = platform->extension(kTKPMIDIExtension, kTKPMIDIVersion);
    CHECK(!midi || midi->version == kTKPMIDIVersion);
    /* A desktop table, when present, names its version and is as large as the dock tile's members. */
    const TKPDesktopInterface *desktop = platform->extension(kTKPDesktopExtension, kTKPDesktopVersion);
    CHECK(!desktop || (desktop->version == kTKPDesktopVersion && desktop->size >= offsetof(TKPDesktopInterface, setDockPicture) + sizeof desktop->setDockPicture));
    if (display) {
        TKPDisplayLinkRef link = NULL;
        CHECK(display->linkCreate(0, on_frame, NULL, &link) == kTKPStatusSuccess && link);
        CHECK(display->linkFrameDuration(link) > 0.004 && display->linkFrameDuration(link) < 0.05);
        display->linkStart(link);
        display->linkStart(link);
        for (int turn = 0; turn < 8; turn++) platform->pumpEvents(0.05);
        CHECK(frames >= 3);
        CHECK(last_target > platform->monotonicTime() - 0.1);
        display->linkStop(link);
        int stopped_at = frames;
        platform->pumpEvents(0.05);
        CHECK(frames == stopped_at);
        display->linkDestroy(link);
        CHECK(display->linkCreate(5, on_frame, NULL, &link) == kTKPStatusInvalid);

        TKPWindowRef shown = NULL;
        TKPWindowConfig shown_config = { sizeof shown_config, "frame", { { 0, 0 }, { 4, 4 } }, false, false };
        CHECK(platform->windowCreate(&shown_config, &shown) == kTKPStatusSuccess);
        uint32_t pixels[16] = { 0 };
        TKPPixelBuffer buffer = { sizeof buffer, pixels, 4, 4, 16, kTKPPixelBgra8 };
        CHECK(display->present(shown, &buffer) == kTKPStatusSuccess);
        buffer.stride = 8;
        CHECK(display->present(shown, &buffer) == kTKPStatusInvalid);
        CHECK(display->presentSurface(shown) == kTKPStatusSuccess);
        platform->windowDestroy(shown);
    }

    /* Storage keeps values by domain and key. */
    const TKPStorageInterface *storage = platform->extension(kTKPStorageExtension, kTKPStorageVersion);
    CHECK(storage != NULL);
    if (storage) {
        char directory[] = "/tmp/platform-storage-XXXXXX";
        CHECK(mkdtemp(directory) != NULL);
        setenv("TKP_STORAGE_DIRECTORY", directory, 1);
        bool found = true;
        size_t length = 99;
        CHECK(storage->get("keys", "missing", NULL, 0, &length, &found) == kTKPStatusSuccess && !found && length == 0);
        const unsigned char value[] = { 1, 2, 3, 4, 5 };
        CHECK(storage->set("keys", "a", value, sizeof value) == kTKPStatusSuccess);
        CHECK(storage->set("keys", "b", value, 2) == kTKPStatusSuccess);
        unsigned char back[8] = { 0 };
        CHECK(storage->get("keys", "a", back, sizeof back, &length, &found) == kTKPStatusSuccess && found && length == 5 && memcmp(back, value, 5) == 0);
        CHECK(storage->get("keys", "a", NULL, 0, &length, &found) == kTKPStatusSuccess && found && length == 5);
        CHECK(storage->get("keys", "a", back, 2, &length, &found) == kTKPStatusSuccess && length == 5);
        CHECK(storage->set("keys", "a", value, 3) == kTKPStatusSuccess);
        CHECK(storage->get("keys", "a", NULL, 0, &length, &found) == kTKPStatusSuccess && length == 3);
        keys_seen = 0;
        CHECK(storage->enumerate("keys", count_key, NULL) == kTKPStatusSuccess && keys_seen == 2);
        CHECK(storage->remove("keys", "a") == kTKPStatusSuccess && storage->remove("keys", "a") == kTKPStatusSuccess);
        CHECK(storage->get("keys", "a", NULL, 0, &length, &found) == kTKPStatusSuccess && !found);
        CHECK(storage->set("../escape", "a", value, 1) == kTKPStatusInvalid && storage->set("keys", "a/b", value, 1) == kTKPStatusInvalid);
        CHECK(storage->purgeDomain("keys") == kTKPStatusSuccess);
        keys_seen = 0;
        CHECK(storage->enumerate("keys", count_key, NULL) == kTKPStatusSuccess && keys_seen == 0);
        rmdir(directory);
    }
    CHECK(platform->extension(kTKPNetworkExtension, kTKPNetworkVersion) == NULL);

    /* Windowing: state, limits, parents, cursors and typed clipboard data. */
    {
        const TKPWindowingInterface *windowing = platform->extension(kTKPWindowingExtension, kTKPWindowingVersion);
        CHECK(windowing != NULL);
        if (windowing) {
            TKPWindowConfig config = { .size = sizeof config, .title = "a", .frame = { { 0, 0 }, { 100, 100 } }, .resizable = true };
            TKPWindowConfig child_config = config;
            TKPWindowRef parent = NULL, child = NULL;
            CHECK(platform->windowCreate(&config, &parent) == kTKPStatusSuccess);
            CHECK(platform->windowCreate(&child_config, &child) == kTKPStatusSuccess);
            CHECK(windowing->getState(parent) == kTKPWindowStateNormal);
            CHECK(windowing->setState(parent, kTKPWindowStateFullscreen, 0) == kTKPStatusSuccess && windowing->getState(parent) == kTKPWindowStateFullscreen);
            CHECK(windowing->setState(parent, kTKPWindowStateNormal, 99) == kTKPStatusInvalid && windowing->getState(parent) == kTKPWindowStateFullscreen);
            CHECK(!windowing->isActive(parent));
            windowing->activate(parent);
            CHECK(windowing->isActive(parent) && !windowing->isActive(child));
            CHECK(windowing->setParent(child, parent, kTKPWindowRolePopup, (TKPRect){ { 1, 1 }, { 10, 10 } }) == kTKPStatusSuccess);
            CHECK(windowing->setParent(child, NULL, kTKPWindowRolePopup, (TKPRect){ { 0, 0 }, { 0, 0 } }) == kTKPStatusInvalid);
            CHECK(windowing->setParent(parent, parent, kTKPWindowRoleDialog, (TKPRect){ { 0, 0 }, { 0, 0 } }) == kTKPStatusInvalid);
            windowing->setCursor(parent, kTKPCursorHidden);
            unsigned char pixel[4] = { 0, 0, 0, 255 };
            CHECK(windowing->setCursorImage(parent, pixel, 1, 1, (TKPPoint){ 0, 0 }) == kTKPStatusSuccess);
            CHECK(windowing->setCursorImage(parent, pixel, 1, 1, (TKPPoint){ 5, 0 }) == kTKPStatusInvalid);
            CHECK(windowing->setPointerLocked(parent, true) == kTKPStatusSuccess);
            CHECK(windowing->scale(parent) >= 1.0);

            void *data = NULL;
            size_t length = 0;
            CHECK(windowing->clipboardCopyData(kTKPClipboardGeneral, "image/png", &data, &length) == kTKPStatusUnavailable);
            CHECK(windowing->clipboardSetData(kTKPClipboardGeneral, "image/png", "abc", 3) == kTKPStatusSuccess);
            CHECK(windowing->clipboardSetData(kTKPClipboardSelection, "text/plain", "sel", 3) == kTKPStatusSuccess);
            CHECK(windowing->clipboardCopyData(kTKPClipboardGeneral, "image/png", &data, &length) == kTKPStatusSuccess && length == 3 && memcmp(data, "abc", 3) == 0);
            platform->free(data);
            CHECK(windowing->clipboardCopyData(kTKPClipboardGeneral, "text/plain", &data, &length) == kTKPStatusUnavailable);
            CHECK(windowing->clipboardSetData(kTKPClipboardGeneral, "image/png", "z", 1) == kTKPStatusSuccess);
            CHECK(windowing->clipboardCopyData(kTKPClipboardGeneral, "image/png", &data, &length) == kTKPStatusSuccess && length == 1);
            platform->free(data);
            keys_seen = 0;
            CHECK(windowing->clipboardEnumerateTypes(kTKPClipboardGeneral, count_key, NULL) == kTKPStatusSuccess && keys_seen == 1);
            const char *const drops[] = { "text/uri-list", "text/plain" };
            windowing->setDropTypes(parent, drops, 2);
            platform->windowDestroy(child);
            platform->windowDestroy(parent);
        }
    }

    /* Input: events posted from outside arrive in order, moves coalesce, focus loss cancels pointers. */
    {
        TKPWindowConfig config = { .size = sizeof config, .title = "input", .frame = { { 0, 0 }, { 100, 100 } }, .resizable = true };
        TKPWindowRef window = NULL;
        CHECK(platform->windowCreate(&config, &window) == kTKPStatusSuccess);
        platform->pumpEvents(0);
        seen_count = 0;
        TKPEvent move = { .size = sizeof move, .type = kTKPEventPointer, .window = window };
        move.u.pointer.phase = kTKPPointerMove;
        move.u.pointer.kind = kTKPPointerKindTouch;
        move.u.pointer.pointerId = 3;
        TKPEvent down = move;
        down.u.pointer.phase = kTKPPointerDown;
        CHECK(platform->postEvent(&down) == kTKPStatusSuccess);
        for (int i = 1; i <= 5; i++) { move.u.pointer.location.x = i; CHECK(platform->postEvent(&move) == kTKPStatusSuccess); }
        TKPEvent other = move;
        other.u.pointer.pointerId = 4;
        other.u.pointer.location.x = 99;
        CHECK(platform->postEvent(&other) == kTKPStatusSuccess);
        platform->pumpEvents(0);
        CHECK(seen_count == 3);
        CHECK(seen[0].u.pointer.phase == kTKPPointerDown);
        CHECK(seen[1].u.pointer.phase == kTKPPointerMove && seen[1].u.pointer.location.x == 5);
        CHECK(seen[2].u.pointer.pointerId == 4 && seen[2].u.pointer.location.x == 99);

        /* A move does not slide past a later down or up of the same pointer. */
        seen_count = 0;
        TKPEvent up = move;
        up.u.pointer.phase = kTKPPointerUp;
        move.u.pointer.location.x = 7;
        platform->postEvent(&move);
        platform->postEvent(&up);
        move.u.pointer.location.x = 8;
        platform->postEvent(&move);
        platform->pumpEvents(0);
        CHECK(seen_count == 3 && seen[0].u.pointer.location.x == 7 && seen[1].u.pointer.phase == kTKPPointerUp && seen[2].u.pointer.location.x == 8);

        /* Scrolls and locked-pointer motion add up. */
        seen_count = 0;
        TKPEvent scroll = { .size = sizeof scroll, .type = kTKPEventScroll, .window = window };
        scroll.u.scroll.dy = 10;
        platform->postEvent(&scroll);
        platform->postEvent(&scroll);
        TKPEvent delta = { .size = sizeof delta, .type = kTKPEventPointerDelta, .window = window };
        delta.u.pointerDelta.dx = 1.5;
        platform->postEvent(&delta);
        platform->postEvent(&delta);
        platform->pumpEvents(0);
        CHECK(seen_count == 2 && seen[0].u.scroll.dy == 20 && seen[1].u.pointerDelta.dx == 3.0);

        /* Text is copied, so the caller's string may go away. */
        seen_count = 0;
        char typed[8] = "ab";
        TKPEvent text = { .size = sizeof text, .type = kTKPEventText, .window = window };
        text.u.text.text = typed;
        TKPEvent key = { .size = sizeof key, .type = kTKPEventKey, .window = window };
        key.u.key.keyCode = 0x1A;
        key.u.key.down = true;
        key.u.key.characters = typed;
        platform->postEvent(&text);
        platform->postEvent(&key);
        typed[0] = 'x';
        platform->pumpEvents(0);
        CHECK(seen_count == 2 && strcmp(seen_text[0], "ab") == 0 && strcmp(seen_text[1], "ab") == 0 && seen[1].u.key.keyCode == 0x1A);

        /* Losing the focus cancels the pointers still in contact, before the focus event. */
        seen_count = 0;
        platform->postEvent(&down);
        TKPEvent focus = { .size = sizeof focus, .type = kTKPEventWindowFocus, .window = window };
        focus.u.focus.focused = false;
        platform->postEvent(&focus);
        platform->pumpEvents(0);
        CHECK(seen_count == 3 && seen[1].type == kTKPEventPointer && seen[1].u.pointer.phase == kTKPPointerCancel &&
              seen[1].u.pointer.pointerId == 3 && seen[2].type == kTKPEventWindowFocus);
        seen_count = 0;
        platform->postEvent(&focus);
        platform->pumpEvents(0);
        CHECK(seen_count == 1);

        /* Application events pass through, and a link is copied. */
        seen_count = 0;
        char link[] = "tunki://open";
        TKPEvent url = { .size = sizeof url, .type = kTKPEventOpenURL };
        url.u.openURL.url = link;
        TKPEvent active = { .size = sizeof active, .type = kTKPEventApplicationActive };
        active.u.active.active = true;
        platform->postEvent(&url);
        platform->postEvent(&active);
        link[0] = 'x';
        platform->pumpEvents(0);
        CHECK(seen_count == 2 && seen[0].type == kTKPEventOpenURL && strcmp(seen_text[0], "tunki://open") == 0);
        CHECK(seen_count == 2 && seen[1].type == kTKPEventApplicationActive && seen[1].u.active.active);

        TKPEvent bad = { .size = 1 };
        CHECK(platform->postEvent(&bad) == kTKPStatusInvalid && platform->postEvent(NULL) == kTKPStatusInvalid);
        platform->windowDestroy(window);
    }

    /* Permissions: the headless platform allows what it has and says so for the rest. */
    {
        const TKPPermissionsInterface *permissions = platform->extension(kTKPPermissionsExtension, kTKPPermissionsVersion);
        CHECK(permissions != NULL);
        if (permissions) {
            CHECK(permissions->status(kTKPPermissionNotifications) == kTKPPermissionStatusAllowed);
            CHECK(permissions->status(kTKPPermissionCamera) == kTKPPermissionStatusUnsupported);
            CHECK(permissions->start(NULL) == kTKPStatusInvalid);
            TKPPermissionsHandler handler = { .size = sizeof handler, .context = NULL, .statusChanged = on_permission };
            CHECK(permissions->start(&handler) == kTKPStatusSuccess);
            CHECK(permissions->request((TKPPermission)99) == kTKPStatusInvalid);
            CHECK(permissions->request(kTKPPermissionCamera) == kTKPStatusSuccess);
            platform->pumpEvents(0.1);
            CHECK(permission_reports == 1 && last_permission == kTKPPermissionCamera && last_permission_status == kTKPPermissionStatusUnsupported);
            permissions->stop();
        }
    }

    /* A loop of the host's own can poll the platform's descriptor, and a watched descriptor runs in the turn. */
    {
        int fds[2];
        TKPWatchRef watch = NULL;
        CHECK(platform->pollDescriptor() >= 0);
        CHECK(platform->nextDeadline() < 0 || platform->nextDeadline() >= 0);
        CHECK(pipe(fds) == 0);
        CHECK(platform->watchDescriptor(fds[0], kTKPWatchReadable, on_ready, NULL, &watch) == kTKPStatusSuccess && watch);
        CHECK(platform->watchDescriptor(-1, kTKPWatchReadable, on_ready, NULL, &watch) == kTKPStatusInvalid);
        platform->pumpEvents(0);
        CHECK(watched_ready == 0);
        CHECK(write(fds[1], "x", 1) == 1);
        CHECK(platform->pumpEvents(1.0) >= 1 && watched_ready == 1);
        platform->unwatchDescriptor(watch);
        CHECK(write(fds[1], "y", 1) == 1);
        platform->pumpEvents(0.01);
        CHECK(watched_ready == 1);
        close(fds[0]);
        close(fds[1]);
        platform->wake();
        CHECK(platform->nextDeadline() == 0);
        platform->pumpEvents(0);
        TKPSurfaceKind kind = kTKPSurfaceSDL;
        CHECK(platform->nativeDisplay(&kind) == NULL && kind == kTKPSurfaceNone);
    }

    /* MIDI, when the platform has a backend: listing, virtual endpoints, and data between them. */
    if (midi) {
        TKPMIDIHandler midi_handler = { sizeof midi_handler, NULL, on_midi_received, on_midi_changed };
        midi->setHandler(&midi_handler);
        midi_listing before = midi_list(midi, 0);
        CHECK(before.total < 1000000);
        int32_t virtual_source = 0, virtual_destination = 0, none = 0;
        CHECK(midi->virtualCreate("tkp test out", kTKPMIDISource, &virtual_source) == kTKPStatusSuccess && virtual_source != 0);
        CHECK(midi->virtualCreate("tkp test in", kTKPMIDIDestination, &virtual_destination) == kTKPStatusSuccess && virtual_destination != 0);
        CHECK(virtual_source != virtual_destination);
        CHECK(midi->virtualCreate(NULL, kTKPMIDISource, &none) == kTKPStatusInvalid);
        midi_listing source_listing = midi_list(midi, virtual_source);
        CHECK(source_listing.found && source_listing.direction == kTKPMIDISource && source_listing.virtual_endpoint);
        midi_listing destination_listing = midi_list(midi, virtual_destination);
        CHECK(destination_listing.found && destination_listing.direction == kTKPMIDIDestination && destination_listing.virtual_endpoint);

        /* A source this program made, connected to this program, delivers what is emitted from it. */
        static const uint8_t note_on[] = { 0x90, 60, 100 };
        static const uint8_t running[] = { 0x90, 60, 100, 62, 100 };
        CHECK(midi->emit(virtual_source, 0, NULL, 0) == kTKPStatusInvalid);
        CHECK(midi->emit(virtual_destination, 0, note_on, sizeof note_on) == kTKPStatusInvalid);
        if (midi->connect(virtual_source) == kTKPStatusSuccess) {
            midi_received = 0;
            CHECK(midi->emit(virtual_source, 0, note_on, sizeof note_on) == kTKPStatusSuccess);
            for (int turn = 0; turn < 20 && !midi_received; turn++) platform->pumpEvents(0.05);
            CHECK(midi_received == 1 && midi_last_endpoint == virtual_source);
            CHECK(midi_last_length == 3 && memcmp(midi_last_data, note_on, 3) == 0);

            /* Running status is resolved into complete messages. */
            midi_received = 0;
            CHECK(midi->emit(virtual_source, 0, running, sizeof running) == kTKPStatusSuccess);
            for (int turn = 0; turn < 20 && midi_received < 2; turn++) platform->pumpEvents(0.05);
            CHECK(midi_received == 2 && midi_last_length == 3 && midi_last_data[0] == 0x90 && midi_last_data[1] == 62);

            /* A system exclusive message arrives whole. */
            uint8_t sysex[400];
            sysex[0] = 0xF0;
            for (int i = 1; i < 399; i++) sysex[i] = (uint8_t)(i & 0x7F);
            sysex[399] = 0xF7;
            midi_received = 0;
            CHECK(midi->emit(virtual_source, 0, sysex, sizeof sysex) == kTKPStatusSuccess);
            for (int turn = 0; turn < 20 && !midi_received; turn++) platform->pumpEvents(0.05);
            CHECK(midi_received == 1 && midi_last_length == sizeof sysex && memcmp(midi_last_data, sysex, sizeof sysex) == 0);

            /* A time in the near future is honored. */
            midi_received = 0;
            double sent = platform->monotonicTime();
            CHECK(midi->emit(virtual_source, sent + 0.1, note_on, sizeof note_on) == kTKPStatusSuccess);
            for (int turn = 0; turn < 20 && !midi_received; turn++) platform->pumpEvents(0.05);
            CHECK(midi_received == 1 && platform->monotonicTime() - sent >= 0.08);

            midi->disconnect(virtual_source);
            midi_received = 0;
            CHECK(midi->emit(virtual_source, 0, note_on, sizeof note_on) == kTKPStatusSuccess);
            for (int turn = 0; turn < 3; turn++) platform->pumpEvents(0.02);
            CHECK(midi_received == 0);
        }

        /* Sending to a destination this program made reaches the handler with its identifier. */
        midi_received = 0;
        CHECK(midi->send(virtual_destination, 0, note_on, sizeof note_on) == kTKPStatusSuccess);
        for (int turn = 0; turn < 20 && !midi_received; turn++) platform->pumpEvents(0.05);
        CHECK(midi_received == 1 && midi_last_endpoint == virtual_destination);
        CHECK(midi_last_length == 3 && memcmp(midi_last_data, note_on, 3) == 0);
        CHECK(midi->send(virtual_source, 0, note_on, sizeof note_on) == kTKPStatusInvalid);
        CHECK(midi->send(0, 0, note_on, sizeof note_on) == kTKPStatusInvalid);
        CHECK(midi->send(virtual_destination, 0, NULL, 0) == kTKPStatusInvalid);
        CHECK(midi->connect(0) == kTKPStatusInvalid);

        midi->virtualDestroy(virtual_source);
        midi->virtualDestroy(virtual_destination);
        CHECK(!midi_list(midi, virtual_source).found);
        CHECK(!midi_list(midi, virtual_destination).found);
        platform->pumpEvents(0.02);
        midi->setHandler(NULL);
    }

    platform->shutdown();
    if (failures == 0) printf("ok\n");
    return failures != 0;
}
