#include "TKPDesktop.h"
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/ps/IOPowerSources.h>
#include <IOKit/ps/IOPSKeys.h>
#include <IOKit/pwr_mgt/IOPMLib.h>

/* PureDarwin's menu and Settings keep their appearance in global CFPreferences.
 * Query these directly instead of depending on any AppKit classes. */
static TKPColorScheme desktop_scheme(void) {
    CFPropertyListRef value = CFPreferencesCopyAppValue(CFSTR("AppleInterfaceStyle"), kCFPreferencesAnyApplication);
    if (!value) return kTKPColorSchemeLight;
    bool dark = CFGetTypeID(value) == CFStringGetTypeID() && CFEqual(value, CFSTR("Dark"));
    CFRelease(value);
    return dark ? kTKPColorSchemeDark : kTKPColorSchemeLight;
}

static uint32_t desktop_accent(void) {
    CFPropertyListRef value = CFPreferencesCopyAppValue(CFSTR("AppleAccentColor"), kCFPreferencesAnyApplication);
    if (!value) return 0;
    int color = -2;
    if (CFGetTypeID(value) == CFNumberGetTypeID()) CFNumberGetValue(value, kCFNumberIntType, &color);
    else if (CFGetTypeID(value) == CFStringGetTypeID()) color = CFStringGetIntValue(value);
    CFRelease(value);
    /* Apple's accent identifiers, with the swatches used by PureDarwin. */
    switch (color) {
        case -1: return 0x8c8c8c;
        case 0: return 0xe5483f;
        case 1: return 0xf08a24;
        case 2: return 0xf2c230;
        case 3: return 0x4cae4f;
        case 4: return 0x2f6fdb;
        case 5: return 0x9b4fd1;
        case 6: return 0xe0457b;
        default: return 0;
    }
}

static bool desktop_accessibility_preference(CFStringRef key) {
    Boolean valid;
    return CFPreferencesGetAppBooleanValue(key, CFSTR("com.apple.universalaccess"), &valid) && valid;
}
static bool desktop_contrast(void) { return desktop_accessibility_preference(CFSTR("increaseContrast")); }
static bool desktop_motion(void) { return desktop_accessibility_preference(CFSTR("reduceMotion")); }

static bool desktop_on_battery(void) {
    CFTypeRef info = IOPSCopyPowerSourcesInfo();
    if (!info) return false;
    CFStringRef source = IOPSGetProvidingPowerSourceType(info);
    bool onBattery = source && CFEqual(source, CFSTR(kIOPSBatteryPowerValue));
    CFRelease(info);
    return onBattery;
}

static double desktop_number(CFDictionaryRef dictionary, CFStringRef key) {
    CFTypeRef value = CFDictionaryGetValue(dictionary, key);
    double number = -1;
    if (value && CFGetTypeID(value) == CFNumberGetTypeID()) CFNumberGetValue(value, kCFNumberDoubleType, &number);
    return number;
}

static double desktop_battery_level(void) {
    CFTypeRef info = IOPSCopyPowerSourcesInfo();
    if (!info) return -1;
    CFArrayRef sources = IOPSCopyPowerSourcesList(info);
    double capacity = 0, maximum = 0;
    for (CFIndex i = 0; sources && i < CFArrayGetCount(sources); i++) {
        CFDictionaryRef source = IOPSGetPowerSourceDescription(info, CFArrayGetValueAtIndex(sources, i));
        if (!source) continue;
        CFTypeRef type = CFDictionaryGetValue(source, CFSTR(kIOPSTypeKey));
        if (!type || !CFEqual(type, CFSTR(kIOPSInternalBatteryType))) continue;
        if (CFDictionaryGetValue(source, CFSTR(kIOPSIsPresentKey)) == kCFBooleanFalse) continue;
        double current = desktop_number(source, CFSTR(kIOPSCurrentCapacityKey));
        double full = desktop_number(source, CFSTR(kIOPSMaxCapacityKey));
        if (current >= 0 && full > 0) { capacity += current; maximum += full; }
    }
    if (sources) CFRelease(sources);
    CFRelease(info);
    return maximum > 0 ? (capacity > maximum ? 1 : capacity / maximum) : -1;
}

typedef struct DesktopInhibition {
    struct DesktopInhibition *next;
    uint64_t token;
    IOPMAssertionID assertions[3];
    size_t count;
} DesktopInhibition;
static DesktopInhibition *desktop_inhibitions;
static uint64_t desktop_next_token = 1;

static void desktop_release_inhibition(DesktopInhibition *inhibition) {
    for (size_t i = 0; i < inhibition->count; i++) IOPMAssertionRelease(inhibition->assertions[i]);
    free(inhibition);
}

static TKPStatus desktop_inhibit(TKPInhibit what, const char *reason, uint64_t *out) {
    if (!what || (what & ~(kTKPInhibitIdle | kTKPInhibitSleep | kTKPInhibitScreenSaver)) || !reason || !out)
        return kTKPStatusInvalid;
    CFStringRef description = CFStringCreateWithCString(NULL, reason, kCFStringEncodingUTF8);
    if (!description) return kTKPStatusInvalid;
    DesktopInhibition *inhibition = calloc(1, sizeof *inhibition);
    if (!inhibition) { CFRelease(description); return kTKPStatusNoMemory; }
    const struct { TKPInhibit flag; CFStringRef type; } types[] = {
        { kTKPInhibitIdle, kIOPMAssertionTypePreventUserIdleSystemSleep },
        { kTKPInhibitSleep, kIOPMAssertionTypePreventSystemSleep },
        { kTKPInhibitScreenSaver, kIOPMAssertionTypePreventUserIdleDisplaySleep },
    };
    for (size_t i = 0; i < sizeof types / sizeof types[0]; i++) {
        if (!(what & types[i].flag)) continue;
        IOPMAssertionID assertion;
        if (IOPMAssertionCreateWithName(types[i].type, kIOPMAssertionLevelOn, description, &assertion) != kIOReturnSuccess) {
            CFRelease(description);
            desktop_release_inhibition(inhibition);
            return kTKPStatusUnavailable;
        }
        inhibition->assertions[inhibition->count++] = assertion;
    }
    CFRelease(description);
    inhibition->token = desktop_next_token++;
    inhibition->next = desktop_inhibitions;
    desktop_inhibitions = inhibition;
    *out = inhibition->token;
    return kTKPStatusSuccess;
}

static void desktop_uninhibit(uint64_t token) {
    for (DesktopInhibition **link = &desktop_inhibitions; *link; link = &(*link)->next) {
        if ((*link)->token != token) continue;
        DesktopInhibition *inhibition = *link;
        *link = inhibition->next;
        desktop_release_inhibition(inhibition);
        return;
    }
}

static TKPDesktopHandler desktop_handler;
static TKPTimerRef desktop_timer;
static TKPColorScheme last_scheme;
static uint32_t last_accent;
static bool last_contrast, last_motion;

static void desktop_check_appearance(void *context) {
    (void)context;
    CFPreferencesAppSynchronize(kCFPreferencesAnyApplication);
    CFPreferencesAppSynchronize(CFSTR("com.apple.universalaccess"));
    TKPColorScheme scheme = desktop_scheme();
    uint32_t accent = desktop_accent();
    bool contrast = desktop_contrast(), motion = desktop_motion();
    bool changed = scheme != last_scheme || accent != last_accent || contrast != last_contrast || motion != last_motion;
    last_scheme = scheme;
    last_accent = accent;
    last_contrast = contrast;
    last_motion = motion;
    if (changed && desktop_handler.appearanceChanged) desktop_handler.appearanceChanged(desktop_handler.context);
}

static void desktop_stop(void) {
    if (desktop_timer) { backend->timerCancel(desktop_timer); desktop_timer = NULL; }
    memset(&desktop_handler, 0, sizeof desktop_handler);
}

static TKPStatus desktop_start(const TKPDesktopHandler *handler) {
    if (!handler || handler->size < offsetof(TKPDesktopHandler, notificationActivated)) return kTKPStatusInvalid;
    if (!darwin_started) return kTKPStatusUnavailable;
    desktop_stop();
    desktop_check_appearance(NULL);
    memcpy(&desktop_handler, handler, handler->size < sizeof desktop_handler ? handler->size : sizeof desktop_handler);
    if (!desktop_handler.appearanceChanged) return kTKPStatusSuccess;
    TKPStatus status = backend->timerCreate(1, true, desktop_check_appearance, NULL, &desktop_timer);
    if (status != kTKPStatusSuccess) desktop_stop();
    return status;
}

static void desktop_reset(void) {
    desktop_stop();
    while (desktop_inhibitions) desktop_uninhibit(desktop_inhibitions->token);
}

static const TKPDesktopInterface darwin_desktop = {
    .size = sizeof(TKPDesktopInterface), .version = kTKPDesktopVersion,
    .start = desktop_start, .stop = desktop_stop, .colorScheme = desktop_scheme, .accentColor = desktop_accent,
    .prefersHighContrast = desktop_contrast, .prefersReducedMotion = desktop_motion,
    .onBattery = desktop_on_battery, .batteryLevel = desktop_battery_level,
    .inhibit = desktop_inhibit, .uninhibit = desktop_uninhibit,
};
