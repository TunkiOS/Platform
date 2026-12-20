#define _GNU_SOURCE
#include "TKPFileOS.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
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


int TKPFileBirthTime(int descriptor, double *seconds) {
    if (!seconds) return -1;
#if defined(__APPLE__)
    struct stat info;
    if (fstat(descriptor, &info) != 0 || info.st_birthtimespec.tv_sec <= 0) return -1;
    *seconds = info.st_birthtimespec.tv_sec + info.st_birthtimespec.tv_nsec / 1e9;
    return 0;
#elif defined(__linux__) && defined(STATX_BTIME) && defined(AT_EMPTY_PATH)
    struct statx info;
    if (statx(descriptor, "", AT_EMPTY_PATH, STATX_BTIME, &info) != 0 ||
        !(info.stx_mask & STATX_BTIME)) return -1;
    *seconds = info.stx_btime.tv_sec + info.stx_btime.tv_nsec / 1e9;
    return 0;
#else
    (void)descriptor;
    return -1;
#endif
}
