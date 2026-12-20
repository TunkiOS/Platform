#define _GNU_SOURCE
#include "TKPFileOS.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#if defined(__linux__)
#include <sys/syscall.h>
#include <unistd.h>
#endif

int TKPFileRenameExclusive(int source, const char *sourceName, int destination, const char *destinationName) {
#if defined(__linux__) && defined(SYS_renameat2)
    return (int)syscall(SYS_renameat2, source, sourceName, destination, destinationName, RENAME_NOREPLACE);
#elif defined(__APPLE__)
    return renameatx_np(source, sourceName, destination, destinationName, RENAME_EXCL);
#else
    errno = ENOTSUP;
    return -1;
#endif
}
