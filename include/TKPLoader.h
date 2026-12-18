/*
 * What a host that is not written in Swift needs to use a platform library:
 * open it by path, get its table, close it. Not part of the contract a
 * platform implements; a library never links this. The Swift layer does the
 * same in `CPlatform.init(libraryPath:handler:)`. On glibc before 2.34 a
 * host links `-ldl`.
 */
#ifndef TKP_LOADER_H
#define TKP_LOADER_H

#include "TKP.h"

#ifdef __cplusplus
extern "C" {
#endif

/** A platform library that is open. */
typedef struct __TKPLibrary *TKPLibraryRef;

/**
 * Opens the shared library at `path` and asks it for the table of the newest
 * contract at or below `version`. On success `*interface` points at the
 * table, which stays valid until the library is closed, and `*library` is
 * the handle to close it with. Returns `kTKPStatusUnavailable` if the
 * library cannot be loaded or exports no `TKPGetInterface`, and
 * `kTKPStatusUnsupported` if it has no table for the version.
 */
TKPStatus TKPLibraryOpen(const char *path, uint32_t version, const TKPInterface **interface, TKPLibraryRef *library);

/** Closes the library. Shut the platform down first; the table is invalid afterwards. */
void TKPLibraryClose(TKPLibraryRef library);

#ifdef __cplusplus
}
#endif

#endif
