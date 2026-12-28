/*
 * sunbell_audio.h -- Expressive zero-asset procedural audio engine for SUNBELL.
 * Features:
 *   - Authentic inharmonic bronze/jade shrine bell synthesis (pentatonic pitch climb!)
 *   - Lush delay/reverb shimmer bus so every chime rings warmly across the sky temple
 *   - Rising harmonic coil-charge hum (real-time modulated)
 *   - Slingshot dash whoosh + ground-slam thump + puff shatter pop
 *   - Grand Harmony Cmaj9 chord bloom + cloud rescue updraft + dusk gong + UI chime
 */
#ifndef SUNBELL_AUDIO_H
#define SUNBELL_AUDIO_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef enum SbSfx {
    SB_SFX_BELL_GOLD = 0,
    SB_SFX_BELL_JADE,
    SB_SFX_DASH,
    SB_SFX_SLAM,
    SB_SFX_PUFF_POP,
    SB_SFX_HARMONY,
    SB_SFX_HURT,
    SB_SFX_RESCUE,
    SB_SFX_UI,
    SB_SFX_GAMEOVER,
    SB_SFX_TICK,
} SbSfx;

#ifdef COZY_NO_AUDIO
static inline void sb_audio_init(void) {}
static inline void sb_audio_shutdown(void) {}
static inline void sb_audio_play(SbSfx sfx, int combo) { (void)sfx; (void)combo; }
static inline void sb_audio_set_charge(float charge) { (void)charge; }
static inline void sb_audio_toggle_mute(void) {}
static inline bool sb_audio_is_muted(void) { return false; }
#else

#include <pthread.h>
#include <pulse/simple.h>

#define SBA_SR        44100
#define SBA_CHUNK     512
#define SBA_VOICES    24
#define SBA_DELAY_LEN 24576 /* ~0.55s warm sky-temple echo */

typedef struct SbaVoice {
    bool     active;
    SbSfx    sfx;
    uint32_t sample;
    uint32_t duration;
    float    freq;
    float    phase;
    float    gain;
    uint32_t rng;
} SbaVoice;

typedef struct SbaState {
    pa_simple      *pa;
    pthread_t       thread;
    pthread_mutex_t lock;
    bool            running;
    bool            ok;
    bool            muted;
    float           charge_target;
    float           charge_cur;
    float           charge_phase;
    float           delay_buf[SBA_DELAY_LEN];
    uint32_t        delay_idx;
    uint32_t        rng;
    SbaVoice        voices[SBA_VOICES];
} SbaState;

static SbaState g_sba;

static float sba_noise(uint32_t *st) {
    uint32_t x = *st;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    *st = x;
    return (float)((int32_t)x) / 2147483648.0f;
}

static float sba_pentatonic(int step) {
    /* C5 D5 E5 G5 A5 C6 D6 E6 G6 A6 C7 */
    static const float kNotes[11] = {
        523.25f, 587.33f, 659.25f, 783.99f, 880.00f,
        1046.50f, 1174.66f, 1318.51f, 1567.98f, 1760.00f, 2093.00f
    };
    if (step < 0) step = 0;
    if (step > 10) step = 10;
    return kNotes[step];
}

static float sba_voice_sample(SbaVoice *v, float t, float p) {
    const float TAU = 6.283185307f;
    switch (v->sfx) {
        case SB_SFX_BELL_GOLD: {
            float f = v->freq;
            float atk = fminf(1.0f, t * 900.0f);
            float e1 = expf(-t * 2.1f);
            float e2 = expf(-t * 3.8f);
            float e3 = expf(-t * 6.5f);
            float e4 = expf(-t * 10.5f);
            float strike = sba_noise(&v->rng) * expf(-t * 140.0f) * 0.16f;
            float w = sinf(TAU * f * t) * e1 * 0.56f
                    + sinf(TAU * f * 2.00f * t) * e2 * 0.24f
                    + sinf(TAU * f * 2.756f * t) * e3 * 0.13f
                    + sinf(TAU * f * 4.07f * t) * e4 * 0.06f
                    + sinf(TAU * f * 0.50f * t) * e1 * 0.18f;
            return (w + strike) * atk * v->gain;
        }
        case SB_SFX_BELL_JADE: {
            float f = v->freq * 0.5f;
            float atk = fminf(1.0f, t * 650.0f);
            float e1 = expf(-t * 1.45f);
            float e2 = expf(-t * 2.8f);
            float e3 = expf(-t * 5.2f);
            float fm = sinf(TAU * f * 1.50f * t) * 0.45f * expf(-t * 5.5f);
            float w = sinf(TAU * f * t + fm) * e1 * 0.60f
                    + sinf(TAU * f * 2.002f * t) * e2 * 0.24f
                    + sinf(TAU * f * 3.01f * t) * e3 * 0.14f
                    + sinf(TAU * f * 4.18f * t) * expf(-t * 9.0f) * 0.06f;
            return w * atk * v->gain;
        }
        case SB_SFX_DASH: {
            float n = sba_noise(&v->rng);
            float f = 190.0f + 260.0f * (1.0f - p);
            v->phase += TAU * f / SBA_SR;
            float env = sinf(fminf(1.0f, p * 4.0f) * 1.57079f) * expf(-t * 11.5f);
            float punch = sinf(v->phase) * expf(-t * 24.0f) * 0.36f;
            return (n * env * 0.24f + punch) * v->gain;
        }
        case SB_SFX_SLAM: {
            float f = 140.0f - 85.0f * p;
            v->phase += TAU * f / SBA_SR;
            float n = sba_noise(&v->rng) * expf(-t * 26.0f) * 0.22f;
            return (sinf(v->phase) * expf(-t * 14.0f) * 0.55f + n) * v->gain;
        }
        case SB_SFX_PUFF_POP: {
            float f = 260.0f + 560.0f * p * p;
            v->phase += TAU * f / SBA_SR;
            float env = expf(-t * 15.0f) * fminf(1.0f, t * 500.0f);
            float spark = sinf(TAU * 1318.51f * t) * expf(-t * 18.0f) * 0.18f;
            return (sinf(v->phase) * 0.36f + spark) * env * v->gain;
        }
        case SB_SFX_HARMONY: {
            /* Lush ascending Cmaj9 temple chord bloom! */
            static const float kChord[5] = { 261.63f, 392.00f, 493.88f, 587.33f, 659.25f };
            float sum = 0.0f;
            for (int i = 0; i < 5; ++i) {
                float dt = t - (float)i * 0.048f;
                if (dt > 0.0f) {
                    float a = fminf(1.0f, dt * 160.0f) * expf(-dt * 1.45f);
                    float f = kChord[i] * 2.0f;
                    sum += (sinf(TAU * f * dt) * 0.52f + sinf(TAU * f * 2.0f * dt) * 0.18f
                          + sinf(TAU * f * 0.5f * dt) * 0.22f) * a * 0.28f;
                }
            }
            return sum * v->gain;
        }
        case SB_SFX_HURT: {
            float f = 185.0f - 95.0f * p;
            v->phase += TAU * f / SBA_SR;
            float env = expf(-t * 9.0f) * fminf(1.0f, t * 400.0f);
            float buzz = sba_noise(&v->rng) * expf(-t * 28.0f) * 0.22f;
            return (sinf(v->phase) * 0.45f + sinf(v->phase * 1.41f) * 0.22f + buzz) * env * v->gain;
        }
        case SB_SFX_RESCUE: {
            float f = 293.66f + 440.0f * sinf(p * 1.57f);
            v->phase += TAU * f / SBA_SR;
            float n = sba_noise(&v->rng) * sinf(p * 3.14159f) * 0.16f;
            return (sinf(v->phase) * 0.28f * sinf(p * 3.14159f) + n) * v->gain;
        }
        case SB_SFX_UI: {
            float f = v->freq;
            float a = fminf(1.0f, t * 800.0f) * expf(-t * 14.0f);
            return (sinf(TAU * f * t) * 0.45f + sinf(TAU * f * 2.0f * t) * 0.15f) * a * v->gain;
        }
        case SB_SFX_GAMEOVER: {
            float f = 196.0f;
            float a = fminf(1.0f, t * 180.0f) * expf(-t * 1.05f);
            return (sinf(TAU * f * t) * 0.50f + sinf(TAU * f * 1.5f * t) * 0.22f
                  + sinf(TAU * f * 2.756f * t) * 0.10f * expf(-t * 3.0f)) * a * v->gain;
        }
        case SB_SFX_TICK: {
            float a = fminf(1.0f, t * 1200.0f) * expf(-t * 36.0f);
            return sinf(TAU * 880.0f * t) * a * 0.16f * v->gain;
        }
    }
    return 0.0f;
}

static void *sba_thread_main(void *arg) {
    (void)arg;
    int16_t buf[SBA_CHUNK * 2];
    const float TAU = 6.283185307f;
    while (g_sba.running) {
        memset(buf, 0, sizeof(buf));
        pthread_mutex_lock(&g_sba.lock);
        bool muted = g_sba.muted;
        for (int i = 0; i < SBA_CHUNK; ++i) {
            float dry = 0.0f;
            float wet_send = 0.0f;
            if (!muted) {
                for (int v = 0; v < SBA_VOICES; ++v) {
                    SbaVoice *vc = &g_sba.voices[v];
                    if (!vc->active) continue;
                    float t = (float)vc->sample / (float)SBA_SR;
                    float p = (float)vc->sample / (float)vc->duration;
                    float s = sba_voice_sample(vc, t, p);
                    dry += s;
                    if (vc->sfx == SB_SFX_BELL_GOLD || vc->sfx == SB_SFX_BELL_JADE ||
                        vc->sfx == SB_SFX_HARMONY || vc->sfx == SB_SFX_GAMEOVER) {
                        wet_send += s * 0.42f;
                    } else if (vc->sfx == SB_SFX_PUFF_POP) {
                        wet_send += s * 0.18f;
                    }
                    vc->sample++;
                    if (vc->sample >= vc->duration) vc->active = false;
                }
                /* Continuous silky coil-charge harmonic hum */
                g_sba.charge_cur += (g_sba.charge_target - g_sba.charge_cur) * 0.0045f;
                if (g_sba.charge_cur > 0.02f) {
                    float cf = 261.63f + g_sba.charge_cur * 523.25f;
                    g_sba.charge_phase += TAU * cf / (float)SBA_SR;
                    if (g_sba.charge_phase > TAU) g_sba.charge_phase -= TAU;
                    float hum = (sinf(g_sba.charge_phase) * 0.08f
                               + sinf(g_sba.charge_phase * 2.0f) * 0.03f) * g_sba.charge_cur;
                    dry += hum;
                    wet_send += hum * 0.25f;
                }
            }
            /* Warm stereo-offset sky-temple echo tail */
            uint32_t d0 = g_sba.delay_idx;
            uint32_t d1 = (d0 + SBA_DELAY_LEN - 9800u) % SBA_DELAY_LEN;
            uint32_t d2 = (d0 + SBA_DELAY_LEN - 17200u) % SBA_DELAY_LEN;
            float tap_l = g_sba.delay_buf[d1] * 0.42f + g_sba.delay_buf[d2] * 0.20f;
            float tap_r = g_sba.delay_buf[(d1 + 2300u) % SBA_DELAY_LEN] * 0.36f + g_sba.delay_buf[d2] * 0.28f;
            g_sba.delay_buf[d0] = wet_send + g_sba.delay_buf[d1] * 0.34f;
            g_sba.delay_idx = (d0 + 1u) % SBA_DELAY_LEN;

            float out_l = tanhf((dry + tap_l) * 0.92f) * 0.85f;
            float out_r = tanhf((dry + tap_r) * 0.92f) * 0.85f;
            buf[i * 2 + 0] = (int16_t)(out_l * 32000.0f);
            buf[i * 2 + 1] = (int16_t)(out_r * 32000.0f);
        }
        pthread_mutex_unlock(&g_sba.lock);
        if (g_sba.pa) {
            int err = 0;
            pa_simple_write(g_sba.pa, buf, sizeof(buf), &err);
        }
    }
    return NULL;
}

static inline void sb_audio_init(void) {
    memset(&g_sba, 0, sizeof(g_sba));
    g_sba.rng = 0x51A7BEEFu;
    pthread_mutex_init(&g_sba.lock, NULL);
    pa_sample_spec ss = { .format = PA_SAMPLE_S16LE, .rate = SBA_SR, .channels = 2 };
    int err = 0;
    g_sba.pa = pa_simple_new(NULL, "SUNBELL", PA_STREAM_PLAYBACK, NULL, "sfx", &ss, NULL, NULL, &err);
    if (!g_sba.pa) { g_sba.ok = false; return; }
    g_sba.ok = true;
    g_sba.running = true;
    if (pthread_create(&g_sba.thread, NULL, sba_thread_main, NULL) != 0) {
        pa_simple_free(g_sba.pa);
        g_sba.pa = NULL;
        g_sba.ok = false;
        g_sba.running = false;
    }
}

static inline void sb_audio_shutdown(void) {
    if (!g_sba.ok) return;
    g_sba.running = false;
    pthread_join(g_sba.thread, NULL);
    if (g_sba.pa) { pa_simple_free(g_sba.pa); g_sba.pa = NULL; }
    pthread_mutex_destroy(&g_sba.lock);
    g_sba.ok = false;
}

static inline void sb_audio_set_charge(float charge) {
    if (!g_sba.ok) return;
    pthread_mutex_lock(&g_sba.lock);
    g_sba.charge_target = charge < 0.0f ? 0.0f : (charge > 1.0f ? 1.0f : charge);
    pthread_mutex_unlock(&g_sba.lock);
}

static inline void sb_audio_toggle_mute(void) {
    if (!g_sba.ok) return;
    pthread_mutex_lock(&g_sba.lock);
    g_sba.muted = !g_sba.muted;
    pthread_mutex_unlock(&g_sba.lock);
}

static inline bool sb_audio_is_muted(void) { return g_sba.muted; }

static inline void sb_audio_play(SbSfx sfx, int combo) {
    if (!g_sba.ok) return;
    pthread_mutex_lock(&g_sba.lock);
    if (!g_sba.muted) {
        int slot = -1;
        uint32_t oldest = 0;
        for (int i = 0; i < SBA_VOICES; ++i) {
            if (!g_sba.voices[i].active) { slot = i; break; }
            if (g_sba.voices[i].sample >= oldest) { oldest = g_sba.voices[i].sample; slot = i; }
        }
        if (slot >= 0) {
            SbaVoice *v = &g_sba.voices[slot];
            v->active = true;
            v->sfx = sfx;
            v->sample = 0;
            v->phase = 0.0f;
            v->gain = 0.42f;
            v->rng = g_sba.rng ^ (uint32_t)(slot * 2654435761u + 17u);
            g_sba.rng = g_sba.rng * 1664525u + 1013904223u;
            v->freq = sba_pentatonic(combo);
            switch (sfx) {
                case SB_SFX_BELL_GOLD: v->duration = (uint32_t)(SBA_SR * 1.45f); v->gain = 0.48f; break;
                case SB_SFX_BELL_JADE: v->duration = (uint32_t)(SBA_SR * 1.95f); v->gain = 0.56f; break;
                case SB_SFX_DASH:      v->duration = (uint32_t)(SBA_SR * 0.24f); v->gain = 0.42f; break;
                case SB_SFX_SLAM:      v->duration = (uint32_t)(SBA_SR * 0.28f); v->gain = 0.46f; break;
                case SB_SFX_PUFF_POP:  v->duration = (uint32_t)(SBA_SR * 0.28f); v->gain = 0.46f; break;
                case SB_SFX_HARMONY:   v->duration = (uint32_t)(SBA_SR * 2.40f); v->gain = 0.62f; break;
                case SB_SFX_HURT:      v->duration = (uint32_t)(SBA_SR * 0.34f); v->gain = 0.48f; break;
                case SB_SFX_RESCUE:    v->duration = (uint32_t)(SBA_SR * 0.48f); v->gain = 0.40f; break;
                case SB_SFX_UI:        v->duration = (uint32_t)(SBA_SR * 0.16f); v->gain = 0.30f; v->freq = 783.99f; break;
                case SB_SFX_GAMEOVER:  v->duration = (uint32_t)(SBA_SR * 2.50f); v->gain = 0.56f; break;
                case SB_SFX_TICK:      v->duration = (uint32_t)(SBA_SR * 0.08f); v->gain = 0.32f; break;
            }
        }
    }
    pthread_mutex_unlock(&g_sba.lock);
}

#endif
#endif
