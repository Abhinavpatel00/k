/*
 * clover_audio.h -- Cozy zero-asset procedural SFX synth for CLOVER HAVEN.
 * Soft Kalimba chimes, dirt till, water sprinkle, harvest sparkle, per-animal voices,
 * coin jingle, furniture thump, day/night bell! PulseAudio-simple thread; no-ops with -DCOZY_NO_AUDIO.
 */
#ifndef CLOVER_AUDIO_H
#define CLOVER_AUDIO_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef enum CloverSfx {
    CLOVER_SFX_STEP = 0,
    CLOVER_SFX_TILL,
    CLOVER_SFX_WATER,
    CLOVER_SFX_PLANT,
    CLOVER_SFX_HARVEST,
    CLOVER_SFX_COIN,
    CLOVER_SFX_PLACE,
    CLOVER_SFX_TALK_RABBIT,
    CLOVER_SFX_TALK_CAT,
    CLOVER_SFX_TALK_DOG,
    CLOVER_SFX_TALK_BEAR,
    CLOVER_SFX_TALK_FOX,
    CLOVER_SFX_TALK_FROG,
    CLOVER_SFX_GIFT,
    CLOVER_SFX_UI,
    CLOVER_SFX_CHIME,
} CloverSfx;

#ifdef COZY_NO_AUDIO
static inline void clover_audio_init(void) {}
static inline void clover_audio_shutdown(void) {}
static inline void clover_audio_play(CloverSfx sfx) { (void)sfx; }
static inline void clover_audio_toggle_mute(void) {}
static inline bool clover_audio_is_muted(void) { return false; }
#else

#include <pthread.h>
#include <pulse/simple.h>

#define CA_SR     44100
#define CA_CHUNK  512
#define CA_VOICES 16

typedef struct CaVoice {
    bool      active;
    CloverSfx sfx;
    uint32_t  sample;
    uint32_t  duration;
    float     phase;
    float     gain;
    uint32_t  rng;
} CaVoice;

typedef struct CaState {
    pa_simple      *pa;
    pthread_t       thread;
    pthread_mutex_t lock;
    bool            running;
    bool            ok;
    bool            muted;
    uint32_t        rng;
    CaVoice         voices[CA_VOICES];
} CaState;

static CaState g_ca;

static float ca_noise(uint32_t *st) {
    uint32_t x = *st;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    *st = x;
    return (float)((int32_t)x) / 2147483648.0f;
}

static float ca_sample(CaVoice *v, float t, float p) {
    const float TAU = 6.283185307f;
    float env = 1.0f;
    switch (v->sfx) {
        case CLOVER_SFX_STEP: {
            float n = ca_noise(&v->rng);
            env = expf(-t * 48.0f);
            return n * env * 0.11f;
        }
        case CLOVER_SFX_TILL: {
            float n = ca_noise(&v->rng);
            v->phase += TAU * (145.0f - 55.0f * p) / CA_SR;
            env = expf(-t * 20.0f);
            return (n * 0.45f + sinf(v->phase) * 0.42f) * env * 0.28f;
        }
        case CLOVER_SFX_WATER: {
            float n = ca_noise(&v->rng);
            float f = 640.0f + 380.0f * sinf(t * 52.0f);
            v->phase += TAU * f / CA_SR;
            env = sinf(p * 3.14159f) * expf(-t * 6.0f);
            return (n * 0.34f + sinf(v->phase) * 0.12f) * env * 0.26f;
        }
        case CLOVER_SFX_PLANT: {
            float f = 290.0f + 240.0f * p;
            v->phase += TAU * f / CA_SR;
            env = sinf(p * 3.14159f) * expf(-t * 14.0f);
            return sinf(v->phase) * env * 0.24f;
        }
        case CLOVER_SFX_HARVEST: {
            float freqs[3] = {523.25f, 659.25f, 783.99f};
            int idx = (int)(t / 0.08f); if (idx > 2) idx = 2;
            v->phase += TAU * freqs[idx] / CA_SR;
            float lt = t - idx * 0.08f;
            env = expf(-lt * 10.0f) * fminf(1.0f, lt * 320.0f);
            return (sinf(v->phase) + 0.25f * sinf(v->phase * 2.0f)) * env * 0.26f;
        }
        case CLOVER_SFX_COIN: {
            float f = (t < 0.07f) ? 987.77f : 1318.51f;
            v->phase += TAU * f / CA_SR;
            env = expf(-t * 10.0f) * fminf(1.0f, t * 400.0f);
            return (sinf(v->phase) + 0.2f * sinf(v->phase * 2.0f)) * env * 0.20f;
        }
        case CLOVER_SFX_PLACE: {
            v->phase += TAU * (180.0f - 80.0f * p) / CA_SR;
            env = expf(-t * 22.0f);
            return sinf(v->phase) * env * 0.34f;
        }
        case CLOVER_SFX_TALK_RABBIT:
        case CLOVER_SFX_TALK_CAT:
        case CLOVER_SFX_TALK_DOG:
        case CLOVER_SFX_TALK_BEAR:
        case CLOVER_SFX_TALK_FOX:
        case CLOVER_SFX_TALK_FROG: {
            static const float base[6] = {620.0f, 540.0f, 430.0f, 260.0f, 480.0f, 340.0f};
            int sp = (int)v->sfx - (int)CLOVER_SFX_TALK_RABBIT;
            float syl = fmodf(t, 0.095f);
            float hop = (t > 0.095f && t < 0.19f) ? 1.18f : (t >= 0.19f ? 1.30f : 1.0f);
            float f = base[sp] * hop + 45.0f * sinf(syl * 52.0f);
            v->phase += TAU * f / CA_SR;
            env = sinf(fminf(1.0f, syl / 0.095f) * 3.14159f) * 0.9f;
            return (sinf(v->phase) + 0.18f * sinf(v->phase * 2.0f)) * env * 0.20f;
        }
        case CLOVER_SFX_GIFT: {
            float freqs[4] = {523.25f, 659.25f, 783.99f, 1046.5f};
            int idx = (int)(t / 0.085f); if (idx > 3) idx = 3;
            v->phase += TAU * freqs[idx] / CA_SR;
            float lt = t - idx * 0.085f;
            env = expf(-lt * 7.5f) * fminf(1.0f, lt * 300.0f);
            return (sinf(v->phase) + 0.28f * sinf(v->phase * 2.0f)) * env * 0.26f;
        }
        case CLOVER_SFX_UI: {
            v->phase += TAU * 740.0f / CA_SR;
            env = expf(-t * 34.0f);
            return sinf(v->phase) * env * 0.18f;
        }
        case CLOVER_SFX_CHIME: {
            float freqs[3] = {587.33f, 880.0f, 1174.66f};
            int idx = (int)(t / 0.14f); if (idx > 2) idx = 2;
            v->phase += TAU * freqs[idx] / CA_SR;
            float lt = t - idx * 0.14f;
            env = expf(-lt * 4.5f) * fminf(1.0f, lt * 220.0f);
            return (sinf(v->phase) + 0.22f * sinf(v->phase * 2.0f)) * env * 0.24f;
        }
    }
    return 0.0f;
}

static void *ca_thread(void *arg) {
    (void)arg;
    float buf[CA_CHUNK];
    while (g_ca.running) {
        memset(buf, 0, sizeof(buf));
        pthread_mutex_lock(&g_ca.lock);
        bool muted = g_ca.muted;
        for (int i = 0; i < CA_VOICES; ++i) {
            CaVoice *v = &g_ca.voices[i];
            if (!v->active) continue;
            for (int s = 0; s < CA_CHUNK; ++s) {
                if (v->sample >= v->duration) { v->active = false; break; }
                float t = (float)v->sample / CA_SR;
                float p = (float)v->sample / (float)v->duration;
                buf[s] += ca_sample(v, t, p) * v->gain;
                v->sample++;
            }
        }
        pthread_mutex_unlock(&g_ca.lock);
        if (muted) memset(buf, 0, sizeof(buf));
        for (int s = 0; s < CA_CHUNK; ++s) {
            if (buf[s] > 0.85f) buf[s] = 0.85f;
            else if (buf[s] < -0.85f) buf[s] = -0.85f;
        }
        int err = 0;
        if (pa_simple_write(g_ca.pa, buf, sizeof(buf), &err) < 0) break;
    }
    return NULL;
}

static inline void clover_audio_init(void) {
    memset(&g_ca, 0, sizeof(g_ca));
    g_ca.rng = 0xC10B1234u;
    pthread_mutex_init(&g_ca.lock, NULL);
    static const pa_sample_spec ss = {
        .format = PA_SAMPLE_FLOAT32LE, .rate = CA_SR, .channels = 1,
    };
    int err = 0;
    g_ca.pa = pa_simple_new(NULL, "clover_haven", PA_STREAM_PLAYBACK, NULL, "sfx", &ss, NULL, NULL, &err);
    if (!g_ca.pa) return;
    g_ca.ok = true;
    g_ca.running = true;
    pthread_create(&g_ca.thread, NULL, ca_thread, NULL);
}

static inline void clover_audio_shutdown(void) {
    if (!g_ca.ok) return;
    g_ca.running = false;
    pthread_join(g_ca.thread, NULL);
    pa_simple_free(g_ca.pa);
    pthread_mutex_destroy(&g_ca.lock);
    g_ca.ok = false;
}

static inline void clover_audio_play(CloverSfx sfx) {
    if (!g_ca.ok) return;
    float dur = 0.22f;
    switch (sfx) {
        case CLOVER_SFX_STEP:        dur = 0.06f; break;
        case CLOVER_SFX_TILL:        dur = 0.16f; break;
        case CLOVER_SFX_WATER:       dur = 0.34f; break;
        case CLOVER_SFX_PLANT:       dur = 0.16f; break;
        case CLOVER_SFX_HARVEST:     dur = 0.32f; break;
        case CLOVER_SFX_COIN:        dur = 0.24f; break;
        case CLOVER_SFX_PLACE:       dur = 0.18f; break;
        case CLOVER_SFX_GIFT:        dur = 0.44f; break;
        case CLOVER_SFX_UI:          dur = 0.07f; break;
        case CLOVER_SFX_CHIME:       dur = 0.60f; break;
        default:                     dur = 0.28f; break;
    }
    pthread_mutex_lock(&g_ca.lock);
    for (int i = 0; i < CA_VOICES; ++i) {
        if (!g_ca.voices[i].active) {
            CaVoice *v = &g_ca.voices[i];
            v->active = true;
            v->sfx = sfx;
            v->sample = 0;
            v->duration = (uint32_t)(dur * CA_SR);
            v->phase = 0.0f;
            v->gain = 0.85f;
            v->rng = (g_ca.rng = g_ca.rng * 1664525u + 1013904223u);
            break;
        }
    }
    pthread_mutex_unlock(&g_ca.lock);
}

static inline void clover_audio_toggle_mute(void) { g_ca.muted = !g_ca.muted; }
static inline bool clover_audio_is_muted(void) { return g_ca.muted; }
#endif
#endif
