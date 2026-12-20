#ifndef TKP_FILE_OS_H
#define TKP_FILE_OS_H

#include <stdint.h>

/* Descriptor-relative, atomic no-replace rename on the platforms that provide it. */
int TKPFileRenameExclusive(int source, const char *sourceName, int destination, const char *destinationName);

#endif
