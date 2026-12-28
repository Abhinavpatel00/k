/*
 * mu_video.h -- tiny video writer (H.264 MP4 via the system `ffmpeg`, compressed).
 *
 * Simple API:
 *   VideoWriter v;
 *   video_open(&v, &(VideoDesc){ .path = "out.mp4", .width = w, .height = h,
 *                                .fps = 30 });
 *   video_write_frame(&v, pixels, row_pitch_bytes);   // each visible frame
 *   video_close(&v);
 *
 * Frames are piped as raw RGBA/BGRA into `ffmpeg` (libx264, yuv420p,
 * +faststart). Odd frame sizes are padded to even automatically.
 */
#ifndef MU_VIDEO_H
#define MU_VIDEO_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum VideoPixelFormat {
    VIDEO_PIXEL_RGBA8 = 0,
    VIDEO_PIXEL_BGRA8
} VideoPixelFormat;

typedef struct VideoDesc {
    const char       *path;
    uint32_t          width;
    uint32_t          height;
    uint32_t          fps;      /* 0 => 30 */
    int               quality;  /* 1..100; 0 => 85 (mapped to x264 CRF) */
    VideoPixelFormat  format;   /* source pixel layout; RGBA8 default */
} VideoDesc;

typedef struct VideoWriter {
    FILE            *pipe;
    uint32_t         width, height, fps;
    int              quality;
    int              crf;
    VideoPixelFormat format;
    uint32_t         frames;
    bool             open;
} VideoWriter;

bool video_open(VideoWriter *v, const VideoDesc *desc);
bool video_write_frame(VideoWriter *v, const uint8_t *pixels, uint32_t row_pitch_bytes);
bool video_close(VideoWriter *v);

#ifdef __cplusplus
}
#endif

#endif /* MU_VIDEO_H */
