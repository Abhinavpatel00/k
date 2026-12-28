/*
 * mu_recorder.h -- reusable desktop screen recorder (hotkey + frame capture + MP4).
 *
 * Wires mu_platform input, mu_vk presented-frame readback and mu_video into a
 * one-call-per-frame recorder (compressed H.264 MP4 via ffmpeg). Apps draw their own REC button/indicator using
 * recorder_is_recording()/elapsed/frames, or just use the built-in hotkey.
 *
 *   Recorder rec;
 *   recorder_init(&rec, &(RecorderDesc){ .fps = 30, .hotkey = MU_KEY_F9 });
 *   // per frame:
 *   recorder_handle_input(&rec, &ctx, &platform);
 *   recorder_begin_frame(&rec, &ctx, dt);   // before frame_begin
 *   Cmd *cmd = frame_begin(&ctx, &view);
 *   ...
 *   frame_end(&ctx);
 *   recorder_end_frame(&rec, &ctx);
 *   // on quit:
 *   recorder_shutdown(&rec);
 */
#ifndef MU_RECORDER_H
#define MU_RECORDER_H

#include "mu_platform.h"
#include "mu_video.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct RecorderDesc {
    const char *path;    /* NULL => "recording_<timestamp>.mp4" in cwd */
    uint32_t    fps;     /* 0 => 30 */
    int         quality; /* 1..100; 0 => 85 */
    MuKey       hotkey;  /* 0 => MU_KEY_F9 */
} RecorderDesc;

typedef struct Recorder {
    VideoWriter video;
    MuKey       hotkey;
    uint32_t    fps;
    int         quality;
    bool        recording;
    bool        capture_pending;
    bool        failed;
    uint64_t    frames;
    double      elapsed;
    double      accumulator;
    char        path[256];
} Recorder;

bool recorder_init(Recorder *r, const RecorderDesc *desc);
void recorder_shutdown(Recorder *r);

/* Start/stop recording. Returns the new recording state. */
bool recorder_toggle(Recorder *r, Ctx *c);

/* Toggles recording when the configured hotkey is pressed. */
void recorder_handle_input(Recorder *r, Ctx *c, const Platform *plat);

/* Call before frame_begin with this frame's dt (requests capture when due). */
void recorder_begin_frame(Recorder *r, Ctx *c, float dt);

/* Call after frame_end (reads back and encodes the captured frame). */
void recorder_end_frame(Recorder *r, Ctx *c);

static inline bool recorder_is_recording(const Recorder *r) {
    return r && r->recording;
}

#ifdef __cplusplus
}
#endif

#endif /* MU_RECORDER_H */
