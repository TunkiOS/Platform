/* Exercises Darwin's ABI and the selected native services without changing
 * network power, associating a radio, or touching an actual keychain item. */
#include "TKPLoader.h"
#include "TKPBluetooth.h"
#include "TKPDesktop.h"
#include "TKPMediaLibrary.h"
#include "TKPDisplay.h"
#include "TKPMetal.h"
#include "TKPPermissions.h"
#include "TKPSecrets.h"
#include "TKPWiFi.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(condition) do { if (!(condition)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); exit(1); } } while (0)

static unsigned callbacks;
static void deliver(void *context, const TKPEvent *event) { (void)context; (void)event; }
static void callback(void *context) { (void)context; callbacks++; }
#ifdef EXPECT_WIFI
static void scan_finished(void *context, uint64_t request, const char *name, const TKPWiFiNetwork *networks, size_t count, TKPStatus status) {
    (void)context; (void)request; (void)name; (void)networks; (void)count; (void)status;
    CHECK(false);
}
static void join_finished(void *context, uint64_t request, const char *name, TKPStatus status) {
    (void)context; (void)request; (void)name; (void)status;
    CHECK(false);
}
#endif
#ifdef EXPECT_BLUETOOTH
static void bluetooth_changed(void *context, TKPBluetoothState state) {
    (void)context;
    CHECK(state == kTKPBluetoothStateUnauthorized);
    callbacks++;
}
#endif

int main(int argc, char **argv) {
    CHECK(argc >= 2);
    const TKPInterface *table = NULL;
    TKPLibraryRef library = NULL;
    CHECK(TKPLibraryOpen(argv[1], 0, &table, &library) == kTKPStatusUnsupported);
    if (argc == 3 && strcmp(argv[2], "disabled") == 0) {
        CHECK(TKPLibraryOpen(argv[1], kTKPVersion, &table, &library) == kTKPStatusUnsupported);
        puts("Darwin trait disabled");
        return 0;
    }
    CHECK(TKPLibraryOpen(argv[1], kTKPVersion, &table, &library) == kTKPStatusSuccess);
    CHECK(table && strcmp(table->name, "darwin") == 0 && table->version == kTKPVersion);
    TKPHost host = { .size = sizeof host, .deliverEvent = deliver };
    CHECK(table->initialize(&host) == kTKPStatusSuccess);
    CHECK(table->initialize(&host) == kTKPStatusInvalid);
    CHECK(table->postCallback(callback, NULL) == kTKPStatusSuccess);
    table->pumpEvents(0);
    CHECK(callbacks == 1);

    TKPWindowConfig config = { .size = sizeof config, .title = "Darwin PAL", .frame = {{0, 0}, {64, 64}} };
    TKPWindowRef window = NULL;
    CHECK(table->windowCreate(&config, &window) == kTKPStatusSuccess && window);
    TKPSurfaceKind kind;
    void *surface = table->windowNativeSurface(window, &kind);
    CHECK(kind == kTKPSurfaceNone && !surface);
    table->windowDestroy(window);

    const TKPMetalInterface *metal = table->extension(kTKPMetalExtension, kTKPMetalVersion);
    CHECK(metal && metal->size == sizeof *metal && metal->version == kTKPMetalVersion);
    CHECK(!table->extension(kTKPMetalExtension, 0));
    CHECK(table->extension(kTKPMetalExtension, 2) == metal);

    const TKPWiFiInterface *wifi = table->extension(kTKPWiFiExtension, 1);
#ifdef EXPECT_WIFI
    CHECK(wifi && wifi->size == sizeof *wifi && wifi->version == kTKPWiFiVersion);
    CHECK(!table->extension(kTKPWiFiExtension, 0));
    TKPWiFiHandler wifiHandler = { .size = sizeof wifiHandler, .scanFinished = scan_finished, .joinFinished = join_finished };
    wifi->setHandler(&wifiHandler);
    CHECK(wifi->scan(1, NULL) == kTKPStatusInvalid);
    CHECK(wifi->join(2, NULL, "test", NULL) == kTKPStatusInvalid);
    CHECK(wifi->setPower(NULL, false) == kTKPStatusInvalid);
    CHECK(!wifi->power(NULL) && !wifi->hardwareAddress(NULL));
    char **names = NULL;
    size_t count = wifi->interfaceNames(&names);
    for (size_t i = 0; i < count; i++) { CHECK(names[i] && names[i][0]); table->free(names[i]); }
    table->free(names);
    wifi->setHandler(NULL);
#else
    CHECK(!wifi);
#endif

    const TKPBluetoothInterface *bluetooth = table->extension(kTKPBluetoothExtension, 1);
#ifdef EXPECT_BLUETOOTH
    CHECK(bluetooth && bluetooth->size == sizeof *bluetooth);
    const TKPBluetoothInterface *gatt = table->extension(kTKPBluetoothExtension, kTKPBluetoothVersion);
    CHECK(gatt && gatt->version == kTKPBluetoothVersion && gatt->gattClient && gatt->gattServer);
    CHECK(!table->extension(kTKPBluetoothExtension, kTKPBluetoothVersion + 1));
    CHECK(bluetooth->connect(3, "test") == kTKPStatusUnsupported);
    const char *services[] = { "180D" };
    CHECK(bluetooth->startScan(services, 1, false) == kTKPStatusUnsupported);
    if (geteuid() != 0) {
        CHECK(bluetooth->state() == kTKPBluetoothStateUnauthorized);
        TKPBluetoothHandler handler = { .size = sizeof handler, .stateChanged = bluetooth_changed };
        bluetooth->setHandler(&handler);
        double deadline = table->monotonicTime() + 1;
        while (callbacks == 1 && table->monotonicTime() < deadline) table->pumpEvents(0.1);
        CHECK(callbacks == 2);
        const TKPPermissionsInterface *permissions = table->extension(kTKPPermissionsExtension, 1);
        CHECK(permissions && permissions->status(kTKPPermissionBluetooth) == kTKPPermissionStatusDenied);
        bluetooth->setHandler(NULL);
    }
#else
    CHECK(!bluetooth);
#endif

    const TKPDesktopInterface *desktop = table->extension(kTKPDesktopExtension, 1);
#ifdef EXPECT_DESKTOP
    CHECK(desktop && desktop->size == sizeof *desktop);
    CHECK(desktop->colorScheme() <= kTKPColorSchemeDark);
    CHECK(desktop->accentColor() <= 0xffffff);
    double level = desktop->batteryLevel();
    CHECK(level >= -1 && level <= 1);
    uint64_t token = 42;
    CHECK(desktop->inhibit(0, "test", &token) == kTKPStatusInvalid && token == 42);
    /* The dock tile is AppKit's on a Mac, which this provider does not link: the table stays at version 1 with those members null. */
    const TKPDesktopInterface *dock = table->extension(kTKPDesktopExtension, kTKPDesktopDockVersion);
    CHECK(dock == desktop && dock->version == kTKPDesktopVersion);
    CHECK(!dock->setBadge && !dock->requestAttention && !dock->cancelAttention && !dock->setDockPicture);
#else
#ifdef EXPECT_FILES
    CHECK(desktop && desktop->start);
#else
    CHECK(!desktop);
#endif
#endif

    const TKPFilesInterface *files = table->extension(kTKPFilesExtension, kTKPFilesVersion);
    const TKPMediaLibraryInterface *media = table->extension(kTKPMediaLibraryExtension, kTKPMediaLibraryVersion);
#ifdef EXPECT_FILES
    CHECK(files && files->version == 1 && files->start && files->perform && files->openReference);
    char path[] = "/tmp/tkp-darwin-file-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0 && write(fd, "x", 1) == 1);
    close(fd);
    TKPFileDescriptor opened = { .size = sizeof opened };
    CHECK(files->open(path, kTKPFileRead, &opened) == kTKPStatusSuccess && opened.length == 1);
    close(opened.descriptor); unlink(path);
#else
    CHECK(!files);
#endif
#ifdef EXPECT_MEDIA
    CHECK(media && media->version == 1 && media->start && media->perform && media->open);
#else
    CHECK(!media);
#endif

    const TKPSecretsInterface *secrets = table->extension(kTKPSecretsExtension, 1);
#ifdef EXPECT_SECRETS
    CHECK(secrets && secrets->size == sizeof *secrets);
    size_t length = 9;
    bool found = true;
    void *bytes = (void *)1;
    CHECK(secrets->copy(NULL, "test", &bytes, &length, &found) == kTKPStatusInvalid);
    CHECK(length == 9 && found && bytes == (void *)1);
    CHECK(secrets->set("test", "test", NULL, 1) == kTKPStatusInvalid);
#else
    CHECK(!secrets);
#endif
    table->shutdown();
    CHECK(table->initialize(&host) == kTKPStatusSuccess);
    table->shutdown();
    TKPLibraryClose(library);
    puts("Darwin PAL ok");
    return 0;
}
