#include "TKPFileMedia.h"
#include <stdlib.h>
#include <string.h>

void TKPFileMediaInfoClear(TKPFileMediaInfo *info) {
    if (!info) return;
    free(info->title); free(info->artist); free(info->album); free(info->albumArtist); free(info->genre);
    free(info->artwork);
    memset(info, 0, sizeof *info);
}

#ifdef TKP_MEDIA_PNG
#include <png.h>

int TKPFileMediaPNGPreview(const void *bytes, size_t length, uint32_t maxWidth, uint32_t maxHeight,
                           uint8_t **rgb, uint32_t *width, uint32_t *height) {
    if (!bytes || !rgb || !width || !height || !maxWidth || !maxHeight ||
        maxWidth > 2048 || maxHeight > 2048 || length > 32u * 1024u * 1024u) return -1;
    png_image image = {0};
    image.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&image, bytes, length)) return -1;
    if (!image.width || !image.height || image.width > 8192 || image.height > 8192 ||
        (uint64_t)image.width * image.height > 16000000) {
        png_image_free(&image); return -1;
    }
    image.format = PNG_FORMAT_RGBA;
    uint8_t *source = malloc(PNG_IMAGE_SIZE(image));
    if (!source || !png_image_finish_read(&image, NULL, source, 0, NULL)) {
        free(source); png_image_free(&image); return -1;
    }
    uint32_t w = image.width, h = image.height;
    if (w > maxWidth) { h = (uint32_t)((uint64_t)h*maxWidth/w); w = maxWidth; }
    if (h > maxHeight) { w = (uint32_t)((uint64_t)w*maxHeight/h); h = maxHeight; }
    if (!w) w = 1;
    if (!h) h = 1;
    uint8_t *output = malloc((size_t)w*h*3);
    if (!output) { free(source); png_image_free(&image); return -1; }
    for (uint32_t y=0;y<h;y++) for (uint32_t x=0;x<w;x++) {
        const uint8_t *p = source+((size_t)y*image.height/h*image.width+(size_t)x*image.width/w)*4;
        uint8_t *q=output+((size_t)y*w+x)*3;
        for (unsigned c=0;c<3;c++) q[c]=(uint8_t)((p[c]*p[3]+255u*(255u-p[3])+127u)/255u);
    }
    free(source); png_image_free(&image); *rgb=output; *width=w; *height=h; return 0;
}
#else
int TKPFileMediaPNGPreview(const void *bytes, size_t length, uint32_t maxWidth, uint32_t maxHeight,
                           uint8_t **rgb, uint32_t *width, uint32_t *height) {
    (void)bytes;(void)length;(void)maxWidth;(void)maxHeight;(void)rgb;(void)width;(void)height;return 1;
}
#endif
