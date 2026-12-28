/*
 * slime_audio.h -- Cozy zero-asset procedural SFX synth for DEWDROP NET.
 * Soft Kalimba/marimba chimes, jelly boings, weighted cast-net whoosh, pond splashes!
 * Runs a tiny PulseAudio-simple thread when available; no-ops with -DSLIME_NO_AUDIO.
 */
#ifndef SLIME_AUDIO_H
#define SLIME_AUDIO_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef enum SlimeSfx {
    SLIME_SFX_BOING = 0,     /* cute soft jelly hop */
    SLIME_SFX_CAST,          /* crisp weighted net whoosh */
    SLIME_SFX_NET_LAND,      /* soft rustle-thump drape */
    SLIME_SFX_CATCH,         /* sparkling marimba catch chime! */
    SLIME_SFX_MULTI_CATCH,   /* euphoric ascending chord! */
    SLIME_SFX_POP_OUT,       /* bubbly release pop */
    SLIME_SFX_BERRY,         /* gentle toss plip */
    SLIME_SFX_EAT,           /* happy double-chomp + wiggle */
    SLIME_SFX_GEM,           /* crystalline dew-gem plink */
    SLIME_SFX_UPGRADE,       /* bright 4-note shrine fanfare */
    SLIME_SFX_SPLASH,        /* soft pond ripple splash */
} SlimeSfx;

#ifdef SLIME_NO_AUDIO
static inline void slime_audio_init(void) {}
static inline void slime_audio_shutdown(void) {}
static inline void slime_audio_play(SlimeSfx sfx) { (void)sfx; }
static inline void slime_audio_toggle_mute(void) {}
static inline bool slime_audio_is_muted(void) { return false; }
#else

#include <pthread.h>
#include <pulse/simple.h>

#define SA_SR     44100
#define SA_CHUNK  512
#define SA_VOICES 16

typedef struct SaVoice {
    bool     active;
    SlimeSfx sfx;
    uint32_t sample;
    uint32_t duration;
    float    phase;
    float    gain;
    uint32_t rng;
} SaVoice;

typedef struct SaState {
    pa_simple      *pa;
    pthread_t       thread;
    pthread_mutex_t lock;
    bool            running;
    bool            ok;
    bool            muted;
    uint32_t        rng;
    SaVoice         voices[SA_VOICES];
} SaState;

static SaState g_sa;

static float sa_noise(uint32_t *st) {
    uint32_t x = *st;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    *st = x;
    return (float)((int32_t)x) / 2147483648.0f;
}

static float sa_note_sample(SaVoice *v, float t, float p) {
    const float TAU = 6.283185307f;
    float env = 1.0f;
    switch (v->sfx) {
        case SLIME_SFX_BOING: {
            float f = 190.0f + 220.0f * (1.0f - expf(-t * 14.0f)) + 28.0f * sinf(t * 48.0f);
            v->phase += TAU * f / SA_SR;
            env = expf(-t * 12.0f) * fminf(1.0f, t * 180.0f);
            return sinf(v->phase) * env * 0.22f;
        }
        case SLIME_SFX_CAST: {
            float n = sa_noise(&v->rng);
            float f = 280.0f + 540.0f * sinf(p * 3.14159f);
            v->phase += TAU * f / SA_SR;
            env = sinf(p * 3.14159f) * expf(-p * 1.4f);
            return (n * 0.35f + sinf(v->phase) * 0.22f) * env * 0.42f;
        }
        case SLIME_SFX_NET_LAND: {
            float n = sa_noise(&v->rng);
            v->phase += TAU * (130.0f - 60.0f * p) / SA_SR;
            env = expf(-t * 22.0f);
            return (n * 0.28f + sinf(v->phase) * 0.45f) * env * 0.34f;
        }
        case SLIME_SFX_CATCH: {
            float f = (t < 0.09f) ? 523.25f : (t < 0.18f ? 659.25f : 783.99f);
            v->phase += TAU * f / SA_SR;
            float lt = fmodf(t, 0.09f);
            env = expf(-lt * 10.0f) * fminf(1.0f, lt * 300.0f) * (1.0f - p * 0.35f);
            return (sinf(v->phase) + 0.25f * sinf(v->phase * 2.0f)) * env * 0.26f;
        }
        case SLIME_SFX_MULTI_CATCH: {
            float freqs[4] = {523.25f, 659.25f, 783.99f, 1046.5f};
            int idx = (int)(t / 0.075f); if (idx > 3) idx = 3;
            v->phase += TAU * freqs[idx] / SA_SR;
            float lt = t - idx * 0.075f;
            env = expf(-lt * 7.5f) * fminf(1.0f, lt * 300.0f);
            return (sinf(v->phase) + 0.30f * sinf(v->phase * 2.0f)) * env * 0.28f;
        }
        case SLIME_SFX_POP_OUT: {
            float f = 260.0f + 480.0f * p;
            v->phase += TAU * f / SA_SR;
            env = sinf(p * 3.14159f) * expf(-t * 14.0f);
            return sinf(v->phase) * env * 0.28f;
        }
        case SLIME_SFX_BERRY: {
            float f = 420.0f - 180.0f * p;
            v->phase += TAU * f / SA_SR;
            env = expf(-t * 24.0f);
            return sinf(v->phase) * env * 0.20f;
        }
        case SLIME_SFX_EAT: {
            float lt = fmodf(t, 0.11f);
            float f = 310.0f + 220.0f * (lt / 0.11f);
            v->phase += TAU * f / SA_SR;
            env = sinf(fminf(1.0f, lt / 0.11f) * 3.14159f);
            return (sinf(v->phase) + 0.2f * sinf(v->phase * 2.0f)) * env * 0.22f;
        }
        case SLIME_SFX_GEM: {
            float f = (t < 0.07f) ? 1046.5f : 1318.5f;
            v->phase += TAU * f / SA_SR;
            env = expf(-t * 11.0f) * fminf(1.0f, t * 400.0f);
            return (sinf(v->phase) + 0.35f * sinf(v->phase * 2.0f)) * env * 0.20f;
        }
        case SLIME_SFX_UPGRADE: {
            float freqs[4] = {440.0f, 554.37f, 659.25f, 880.0f};
            int idx = (int)(t / 0.11f); if (idx > 3) idx = 3;
            v->phase += TAU * freqs[idx] / SA_SR;
            float lt = t - idx * 0.11f;
            env = expf(-lt * 6.0f) * fminf(1.0f, lt * 260.0f);
            return (sinf(v->phase) + 0.28f * sinf(v->phase * 2.0f)) * env * 0.28f;
        }
        case SLIME_SFX_SPLASH: {
            float n = sa_noise(&v->rng);
            float f = 320.0f + 160.0f * sinf(t * 28.0f);
            v->phase += TAU * f / SA_SR;
            env = expf(-t * 9.0f) * fminf(1.0f, t * 120.0f);
            return (n * 0.55f + sinf(v->phase) * 0.15f) * env * 0.28f;
        }
    }
    return 0.0f;
}

static void *sa_thread(void *arg) {
    (void)arg;
    float buf[SA_CHUNK];
    while (g_sa.running) {
        memset(buf, 0, sizeof(buf));
        pthread_mutex_lock(&g_sa.lock);
        bool muted = g_sa.muted;
        for (int i = 0; i < SA_VOICES; ++i) {
            SaVoice *v = &g_sa.voices[i];
            if (!v->active) continue;
            for (int s = 0; s < SA_CHUNK; ++s) {
                if (v->sample >= v->duration) { v->active = false; break; }
                float t = (float)v->sample / SA_SR;
                float p = (float)v->sample / (float)v->duration;
                buf[s] += sa_note_sample(v, t, p) * v->gain;
                v->sample++;
            }
        }
        pthread_mutex_unlock(&g_sa.lock);
        if (muted) memset(buf, 0, sizeof(buf));
        for (int s = 0; s < SA_CHUNK; ++s) {
            if (buf[s] > 0.85f) buf[s] = 0.85f;
            else if (buf[s] < -0.85f) buf[s] = -0.85f;
        }
        int err = 0;
        if (pa_simple_write(g_sa.pa, buf, sizeof(buf), &err) < 0) break;
    }
    return NULL;
}

static inline void slime_audio_init(void) {
    memset(&g_sa, 0, sizeof(g_sa));
    g_sa.rng = 0xD00D1234u;
    pthread_mutex_init(&g_sa.lock, NULL);
    static const pa_sample_spec ss = {
        .format = PA_SAMPLE_FLOAT32LE, .rate = SA_SR, .channels = 1,
    };
    int err = 0;
    g_sa.pa = pa_simple_new(NULL, "dewdrop_net", PA_STREAM_PLAYBACK, NULL, "sfx", &ss, NULL, NULL, &err);
    if (!g_sa.pa) return;
    g_sa.ok = true;
    g_sa.running = true;
    pthread_create(&g_sa.thread, NULL, sa_thread, NULL);
}

static inline void slime_audio_shutdown(void) {
    if (!g_sa.ok) return;
    g_sa.running = false;
    pthread_join(g_sa.thread, NULL);
    pa_simple_free(g_sa.pa);
    pthread_mutex_destroy(&g_sa.lock);
    g_sa.ok = false;
}

static inline void slime_audio_play(SlimeSfx sfx) {
    if (!g_sa.ok) return;
    float dur = 0.25f;
    switch (sfx) {
        case SLIME_SFX_BOING:       dur = 0.24f; break;
        case SLIME_SFX_CAST:        dur = 0.26f; break;
        case SLIME_SFX_NET_LAND:    dur = 0.20f; break;
        case SLIME_SFX_CATCH:       dur = 0.36f; break;
        case SLIME_SFX_MULTI_CATCH: dur = 0.50f; break;
        case SLIME_SFX_POP_OUT:     dur = 0.16f; break;
        case SLIME_SFX_BERRY:       dur = 0.14f; break;
        case SLIME_SFX_EAT:         dur = 0.24f; break;
        case SLIME_SFX_GEM:         dur = 0.28f; break;
        case SLIME_SFX_UPGRADE:     dur = 0.62f; break;
        case SLIME_SFX_SPLASH:      dur = 0.34f; break;
    }
    pthread_mutex_lock(&g_sa.lock);
    for (int i = 0; i < SA_VOICES; ++i) {
        if (!g_sa.voices[i].active) {
            SaVoice *v = &g_sa.voices[i];
            v->active = true;
            v->sfx = sfx;
            v->sample = 0;
            v->duration = (uint32_t)(dur * SA_SR);
            v->phase = 0.0f;
            v->gain = 0.90f;
            v->rng = (g_sa.rng = g_sa.rng * 1664525u + 1013904223u);
            break;
        }
    }
    pthread_mutex_unlock(&g_sa.lock);
}

static inline void slime_audio_toggle_mute(void) { g_sa.muted = !g_sa.muted; }
static inline bool slime_audio_is_muted(void) { return g_sa.muted; }
#endif
#endif
