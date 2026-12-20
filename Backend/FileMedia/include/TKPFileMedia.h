#ifndef TKP_FILE_MEDIA_H
#define TKP_FILE_MEDIA_H
#include <stddef.h>
#include <stdint.h>

/* Internal helpers. All output allocations are caller-owned and freed with free(). */
typedef struct TKPFileMediaInfo {
    char *title, *artist, *album, *albumArtist, *genre;
    double duration;
    uint32_t width, height, track, disc;
    uint8_t *artwork;
    size_t artworkLength;
} TKPFileMediaInfo;

void TKPFileMediaInfoClear(TKPFileMediaInfo *info);
int TKPFileMediaProbe(int descriptor, TKPFileMediaInfo *info);
int TKPFileMediaVideoPreview(int descriptor, uint32_t maxWidth, uint32_t maxHeight,
                              uint8_t **rgb, uint32_t *width, uint32_t *height);
int TKPFileMediaPNGPreview(const void *bytes, size_t length, uint32_t maxWidth, uint32_t maxHeight,
                            uint8_t **rgb, uint32_t *width, uint32_t *height);
int TKPFileMediaWriteTags(int descriptor, const char *mime, uint32_t fields,
                          const char *title, const char *artist, const char *album,
                          const char *genre, uint32_t track);
#endif
