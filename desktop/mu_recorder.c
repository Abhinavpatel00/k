/*
 * mu_recorder.c -- reusable desktop screen recorder implementation.
 */
#include "mu_recorder.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

static bool recorder_video_format(Format fmt, VideoPixelFormat *out) {
    switch (fmt) {
        case FORMAT_B8G8R8A8_UNORM:
        case FORMAT_B8G8R8A8_SRGB:
            *out = VIDEO_PIXEL_BGRA8;
            return true;
        case FORMAT_R8G8B8A8_UNORM:
        case FORMAT_R8G8B8A8_SRGB:
            *out = VIDEO_PIXEL_RGBA8;
            return true;
        default:
            return false;
    }
}

bool recorder_init(Recorder *r, const RecorderDesc *desc) {
    if (!r) return false;
    memset(r, 0, sizeof(*r));
    r->fps     = (desc && desc->fps) ? desc->fps : 30u;
    r->quality = (desc && desc->quality) ? desc->quality : 85;
    r->hotkey  = (desc && desc->hotkey) ? desc->hotkey : MU_KEY_F9;
    if (desc && desc->path && desc->path[0]) {
        snprintf(r->path, sizeof(r->path), "%s", desc->path);
    } else {
        time_t now = time(NULL);
        struct tm tmv;
        localtime_r(&now, &tmv);
        strftime(r->path, sizeof(r->path), "recording_%Y%m%d_%H%M%S.mp4", &tmv);
    }
    return true;
}

static bool recorder_start(Recorder *r, Ctx *c) {
    if (!c || !c->swapchain.cold.swapchain) {
        fprintf(stderr, "[recorder] no swapchain to record\n");
        return false;
    }
    uint32_t w = c->swapchain.cold.width;
    uint32_t h = c->swapchain.cold.height;
    Format fmt = c->swapchain.cold.format;
    VideoPixelFormat pf;
    if (!w || !h || !recorder_video_format(fmt, &pf)) {
        fprintf(stderr, "[recorder] unsupported swapchain format (%d)\n", (int)fmt);
        return false;
    }
    if (!video_open(&r->video, &(VideoDesc){
            .path    = r->path,
            .width   = w,
            .height  = h,
            .fps     = r->fps,
            .quality = r->quality,
            .format  = pf,
        })) {
        fprintf(stderr, "[recorder] failed to open %s\n", r->path);
        return false;
    }
    r->recording       = true;
    r->capture_pending = false;
    r->failed          = false;
    r->frames          = 0;
    r->elapsed         = 0.0;
    r->accumulator     = 0.0;
    printf("[recorder] recording %ux%u @ %u fps -> %s\n", w, h, r->fps, r->path);
    return true;
}

static void recorder_stop(Recorder *r) {
    if (!r->recording) return;
    r->recording = false;
    r->capture_pending = false;
    if (r->video.open) video_close(&r->video);
    if (!r->failed) {
        printf("[recorder] saved %s (%llu frames, %.1fs)\n",
               r->path, (unsigned long long)r->frames, r->elapsed);
    }
}

bool recorder_toggle(Recorder *r, Ctx *c) {
    if (!r) return false;
    if (r->recording) {
        recorder_stop(r);
        return false;
    }
    return recorder_start(r, c);
}

void recorder_handle_input(Recorder *r, Ctx *c, const Platform *plat) {
    if (!r || !c || !plat) return;
    if (mu_input_key_pressed(&plat->input, r->hotkey)) {
        recorder_toggle(r, c);
    }
}

void recorder_begin_frame(Recorder *r, Ctx *c, float dt) {
    if (!r || !c || !r->recording) return;
    if (dt <= 0.0f || dt > 0.25f) dt = 1.0f / (float)r->fps;
    double period = 1.0 / (double)r->fps;
    r->elapsed     += (double)dt;
    r->accumulator += (double)dt;
    if (r->accumulator < period) return;
    r->accumulator -= period;
    if (r->accumulator > period * 4.0) r->accumulator = 0.0;
    if (frame_capture_request(c) == STATUS_OK) {
        r->capture_pending = true;
    } else {
        fprintf(stderr, "[recorder] capture request failed; stopping\n");
        r->failed = true;
        recorder_stop(r);
    }
}

void recorder_end_frame(Recorder *r, Ctx *c) {
    if (!r || !c || !r->recording) return;
    if (!r->capture_pending) return;
    r->capture_pending = false;
    if (!frame_capture_pending(c)) return;

    FramePixels px;
    GpuStatus st = frame_capture_read(c, &px);
    if (st != STATUS_OK || !px.data) {
        fprintf(stderr, "[recorder] frame read failed (%d); stopping\n", (int)st);
        r->failed = true;
        recorder_stop(r);
        return;
    }
    if (px.width != r->video.width || px.height != r->video.height) {
        fprintf(stderr, "[recorder] swapchain resized during recording; stopping\n");
        r->failed = true;
        recorder_stop(r);
        return;
    }
    if (!video_write_frame(&r->video, px.data, px.row_pitch_bytes)) {
        fprintf(stderr, "[recorder] frame encode failed; stopping\n");
        r->failed = true;
        recorder_stop(r);
        return;
    }
    ++r->frames;
}

void recorder_shutdown(Recorder *r) {
    if (!r) return;
    if (r->recording) recorder_stop(r);
    if (r->video.open) video_close(&r->video);
}
