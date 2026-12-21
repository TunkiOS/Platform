/* The Linux dock tile against a launcher on a private session bus
 * (Tests/launcher_observer.py), run by Scripts/test-dock-tile.sh: the badge
 * and attention go out as launcher entry updates, and the launcher opens the
 * dock menu, which the application refreshes, and chooses an item from it. */
#define _POSIX_C_SOURCE 200809L
#include "TKPLoader.h"
#include "TKPDesktop.h"
#include "TKPWindowing.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); exit(1); } } while (0)

static const TKPDesktopInterface *desktop;
static uint32_t chosen_menu, chosen_tag;
static int opened;

static void deliver(void *context, const TKPEvent *event) { (void)context; (void)event; }

static void chosen(void *context, uint32_t menu, uint32_t tag) {
    (void)context;
    chosen_menu = menu;
    chosen_tag = tag;
}

static void set_menu(bool refreshed) {
    TKPMenuItem speeds[] = {
        {.size = sizeof(TKPMenuItem), .tag = 21, .title = "Fast", .enabled = true, .checked = true},
        {.size = sizeof(TKPMenuItem), .tag = 22, .title = "Slow", .enabled = false},
    };
    TKPMenuItem items[] = {
        {.size = sizeof(TKPMenuItem), .tag = 11, .title = "New Window", .enabled = true},
        {.size = sizeof(TKPMenuItem), .tag = 12, .title = "Pause_All", .enabled = true},
        {.size = sizeof(TKPMenuItem), .separator = true},
        {.size = sizeof(TKPMenuItem), .tag = 20, .title = "Speed", .enabled = true, .children = speeds, .childCount = 2},
        {.size = sizeof(TKPMenuItem), .tag = 30, .title = "Refreshed", .enabled = true},
    };
    CHECK(desktop->setMenu(kTKPMenuDock, items, refreshed ? 5 : 4) == kTKPStatusSuccess);
}

/* The launcher asks before it shows the menu; the application brings it up to date. */
static void will_open(void *context) {
    (void)context;
    opened++;
    set_menu(true);
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    const TKPInterface *core = NULL;
    TKPLibraryRef library = NULL;
    CHECK(TKPLibraryOpen(argv[1], kTKPVersion, &core, &library) == kTKPStatusSuccess);
    TKPHost host = {.size = sizeof host, .deliverEvent = deliver};
    CHECK(core->initialize(&host) == kTKPStatusSuccess);
    const TKPWindowingInterface *windowing = core->extension(kTKPWindowingExtension, kTKPWindowingVersion);
    CHECK(windowing && windowing->setApplicationId);
    windowing->setApplicationId("org.tunki.DockTest");
    desktop = core->extension(kTKPDesktopExtension, kTKPDesktopDockVersion);
    CHECK(desktop && desktop->version == kTKPDesktopDockVersion && desktop->setBadge && desktop->setMenu);
    TKPDesktopHandler handler = {.size = sizeof handler, .menuItemChosen = chosen, .dockMenuWillOpen = will_open};
    CHECK(desktop->start(&handler) == kTKPStatusSuccess);

    CHECK(desktop->setBadge("7") == kTKPStatusSuccess);
    uint64_t critical = 0, informational = 0;
    CHECK(desktop->requestAttention(kTKPAttentionCritical, &critical) == kTKPStatusSuccess && critical);
    CHECK(desktop->requestAttention(kTKPAttentionInformational, &informational) == kTKPStatusSuccess);
    CHECK(informational && informational != critical);
    set_menu(false);
    CHECK(desktop->setMenu(1, NULL, 0) == kTKPStatusUnsupported);
    TKPMenuItem truncated = {.size = 4};
    CHECK(desktop->setMenu(kTKPMenuDock, &truncated, 1) == kTKPStatusInvalid);
    CHECK(desktop->setMenu(kTKPMenuDock, NULL, 1) == kTKPStatusInvalid);

    double deadline = core->monotonicTime() + 15;
    while (!chosen_tag && core->monotonicTime() < deadline) core->pumpEvents(0.05);
    CHECK(opened >= 1);
    CHECK(chosen_menu == kTKPMenuDock && chosen_tag == 11);

    /* Clearing everything sends an entry with no count, no urgency and no menu. */
    desktop->cancelAttention(critical);
    desktop->cancelAttention(critical);
    desktop->cancelAttention(informational);
    CHECK(desktop->setBadge("x") == kTKPStatusUnsupported);
    CHECK(desktop->setBadge(NULL) == kTKPStatusSuccess);
    CHECK(desktop->setMenu(kTKPMenuDock, NULL, 0) == kTKPStatusSuccess);
    deadline = core->monotonicTime() + 1;
    while (core->monotonicTime() < deadline) core->pumpEvents(0.05);

    desktop->stop();
    core->shutdown();
    TKPLibraryClose(library);
    puts("dock tile test passed");
    return 0;
}
