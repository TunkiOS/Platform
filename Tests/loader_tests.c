/* Checks the host-side loader against a platform library: loader_tests <library>. */
#include "TKPLoader.h"

#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(condition) do { if (!(condition)) { printf("FAIL line %d: %s\n", __LINE__, #condition); failures++; } } while (0)

int main(int argc, char **argv) {
    const TKPInterface *table = NULL;
    TKPLibraryRef library = NULL;
    if (argc < 2) { printf("usage: loader_tests <library>\n"); return 2; }

    CHECK(TKPLibraryOpen(NULL, kTKPVersion, &table, &library) == kTKPStatusInvalid);
    CHECK(TKPLibraryOpen(argv[1], kTKPVersion, NULL, &library) == kTKPStatusInvalid);
    CHECK(TKPLibraryOpen("/no/such/library", kTKPVersion, &table, &library) == kTKPStatusUnavailable && !table && !library);
    CHECK(TKPLibraryOpen("/usr/lib/libSystem.B.dylib", kTKPVersion, &table, &library) == kTKPStatusUnavailable || table == NULL);
    CHECK(TKPLibraryOpen(argv[1], 0, &table, &library) == kTKPStatusUnsupported && !table && !library);
    CHECK(TKPLibraryOpen(argv[1], kTKPVersion, &table, &library) == kTKPStatusSuccess && table && library);
    if (table) CHECK(strcmp(table->name, "posix") == 0 && table->version == kTKPVersion);
    TKPLibraryClose(library);
    TKPLibraryClose(NULL);
    if (failures == 0) printf("ok\n");
    return failures != 0;
}
