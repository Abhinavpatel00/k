/*
 * mu_video.c -- compressed H.264 MP4 writer piping raw frames to ffmpeg.
 */
#define _POSIX_C_SOURCE 200809L

#include "mu_video.h"

#include <stdlib.h>
#include <string.h>

static bool shell_quote(char *dst, size_t dst_size, const char *src) {
    size_t o = 0;
    if (dst_size < 3u) return false;
    dst[o++] = '\'';
    for (const char *p = src; *p; ++p) {
        if (*p == '\'') {
            if (o + 4u >= dst_size) return false;
            dst[o++] = '\'';
            dst[o++] = '\\';
            dst[o++] = '\'';
            dst[o++] = '\'';
        } else {
            if (o + 2u >= dst_size) return false;
            dst[o++] = *p;
        }
    }
    if (o + 2u > dst_size) return false;
    dst[o++] = '\'';
    dst[o] = '\0';
    return true;
}

bool video_open(VideoWriter *v, const VideoDesc *desc) {
    if (!v || !desc || !desc->path || desc->path[0] == '\0') return false;
    if (desc->width == 0u || desc->height == 0u) return false;

    memset(v, 0, sizeof(*v));
    v->width   = desc->width;
    v->height  = desc->height;
    v->fps     = desc->fps ? desc->fps : 30u;
    v->quality = desc->quality ? desc->quality : 85;
    if (v->quality < 1)   v->quality = 1;
    if (v->quality > 100) v->quality = 100;
    v->format  = desc->format;

    /* Map 1..100 quality to x264 CRF (lower = better): q85 => CRF 18. */
    int crf = (100 - v->quality) * 30 / 100 + 14;
    if (crf < 12) crf = 12;
    if (crf > 40) crf = 40;
    v->crf = crf;

    const char *pix_fmt = (v->format == VIDEO_PIXEL_BGRA8) ? "bgra" : "rgba";

    size_t path_len = strlen(desc->path);
    size_t cmd_size = path_len * 4u + 512u;
    char *quoted = (char *)malloc(path_len * 4u + 8u);
    char *cmd = (char *)malloc(cmd_size);
    if (!quoted || !cmd) {
        free(quoted);
        free(cmd);
        return false;
    }
    if (!shell_quote(quoted, path_len * 4u + 8u, desc->path)) {
        free(quoted);
        free(cmd);
        return false;
    }
    snprintf(cmd, cmd_size,
             "ffmpeg -hide_banner -loglevel error -y "
             "-f rawvideo -pix_fmt %s -s %ux%u -r %u -i - "
             "-an -vf \"pad=ceil(iw/2)*2:ceil(ih/2)*2\" "
             "-c:v libx264 -preset veryfast -crf %d -pix_fmt yuv420p "
             "-movflags +faststart %s",
             pix_fmt, v->width, v->height, v->fps, v->crf, quoted);
    free(quoted);

    v->pipe = popen(cmd, "w");
    free(cmd);
    if (!v->pipe) return false;
    v->open = true;
    return true;
}

bool video_write_frame(VideoWriter *v, const uint8_t *pixels, uint32_t row_pitch_bytes) {
    if (!v || !v->open || !v->pipe || !pixels) return false;

    uint32_t tight = v->width * 4u;
    uint32_t pitch = row_pitch_bytes ? row_pitch_bytes : tight;
    if (pitch < tight) return false;

    if (pitch == tight) {
        if (fwrite(pixels, 1u, (size_t)tight * v->height, v->pipe) != (size_t)tight * v->height)
            return false;
    } else {
        for (uint32_t y = 0; y < v->height; ++y) {
            const uint8_t *row = pixels + (size_t)y * pitch;
            if (fwrite(row, 1u, tight, v->pipe) != tight) return false;
        }
    }
    ++v->frames;
    return true;
}

bool video_close(VideoWriter *v) {
    if (!v || !v->open || !v->pipe) return false;
    FILE *p = v->pipe;
    bool ok = (fflush(p) == 0);
    int rc = pclose(p);
    if (rc != 0) ok = false;
    memset(v, 0, sizeof(*v));
    return ok;
}
