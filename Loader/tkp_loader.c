/* The host-side loader declared in TKPLoader.h. */
#include "TKPLoader.h"

#include <dlfcn.h>
#include <stdlib.h>

struct __TKPLibrary {
    void *handle;
};

TKPStatus TKPLibraryOpen(const char *path, uint32_t version, const TKPInterface **interface, TKPLibraryRef *library) {
    if (!path || !interface || !library) return kTKPStatusInvalid;
    void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!handle) return kTKPStatusUnavailable;
    TKPGetInterfaceFunction get = NULL;
    void *symbol = dlsym(handle, "TKPGetInterface");
    if (!symbol) { dlclose(handle); return kTKPStatusUnavailable; }
    /* A data pointer from dlsym is a function here: POSIX requires the conversion to work. */
    *(void **)&get = symbol;
    const TKPInterface *table = get(version);
    if (!table) { dlclose(handle); return kTKPStatusUnsupported; }
    struct __TKPLibrary *opened = calloc(1, sizeof *opened);
    if (!opened) { dlclose(handle); return kTKPStatusNoMemory; }
    opened->handle = handle;
    *interface = table;
    *library = opened;
    return kTKPStatusSuccess;
}

void TKPLibraryClose(TKPLibraryRef library) {
    if (!library) return;
    dlclose(library->handle);
    free(library);
}
