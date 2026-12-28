/*
 * audio.c -- Procedural cozy synth & ambience engine (kalimba, rain, chirps, chimes).
 * Uses libpulse-simple on a background pthread; falls back silently if unavailable.
 */
#include "game.h"
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifndef COZY_NO_AUDIO
#include <pthread.h>
#include <pulse/simple.h>
#include <pulse/error.h>
#endif

#define SAMPLE_RATE 44100
#define MAX_VOICES  16

typedef struct Voice {
    bool  active;
    int   id;
    float t;
    float dur;
    float freq;
    float freq_end;
    float gain;
} Voice;

typedef struct PendingSfx {
    uint8_t id;
    float   jitter;
} PendingSfx;

static volatile bool g_muted = false;
static volatile bool g_rain  = false;
static volatile bool g_music = false;
static volatile bool g_dusk  = false;

#ifndef COZY_NO_AUDIO
static pthread_t       g_thread;
static volatile bool   g_running = false;
static pa_simple      *g_pa      = NULL;
static pthread_mutex_t g_lock    = PTHREAD_MUTEX_INITIALIZER;
static PendingSfx      g_queue[32];
static int             g_qhead   = 0;
static int             g_qtail   = 0;

static void trigger_voice(Voice *voices, SfxId id, float jitter) {
    int slot = 0;
    for (int i = 0; i < MAX_VOICES; ++i) {
        if (!voices[i].active) { slot = i; break; }
        if (voices[i].t > voices[slot].t) slot = i;
    }
    float p = 1.0f + jitter;
    Voice v = { .active = true, .id = (int)id, .t = 0.0f, .dur = 0.25f, .freq = 440.0f, .freq_end = 440.0f, .gain = 0.14f };
    switch (id) {
    case SFX_CLICK:        v.freq = 660*p; v.freq_end = 780*p; v.dur = 0.06f; v.gain = 0.09f; break;
    case SFX_STEP:         v.freq = 160*p; v.freq_end = 90*p;  v.dur = 0.05f; v.gain = 0.05f; break;
    case SFX_TILL:         v.freq = 140*p; v.freq_end = 75*p;  v.dur = 0.11f; v.gain = 0.13f; break;
    case SFX_PLANT:        v.freq = 360*p; v.freq_end = 540*p; v.dur = 0.12f; v.gain = 0.10f; break;
    case SFX_WATER:        v.freq = 520*p; v.freq_end = 820*p; v.dur = 0.16f; v.gain = 0.09f; break;
    case SFX_HARVEST:      v.freq = 523*p; v.freq_end = 784*p; v.dur = 0.28f; v.gain = 0.14f; break;
    case SFX_PET:          v.freq = 587*p; v.freq_end = 880*p; v.dur = 0.22f; v.gain = 0.12f; break;
    case SFX_BRUSH:        v.freq = 740*p; v.freq_end = 1046*p;v.dur = 0.20f; v.gain = 0.09f; break;
    case SFX_TREAT:        v.freq = 440*p; v.freq_end = 660*p; v.dur = 0.24f; v.gain = 0.12f; break;
    case SFX_ANIMAL_CHIRP: v.freq = 680*p; v.freq_end = 960*p; v.dur = 0.14f; v.gain = 0.08f; break;
    case SFX_FETCH:        v.freq = 320*p; v.freq_end = 620*p; v.dur = 0.16f; v.gain = 0.11f; break;
    case SFX_COOK:         v.freq = 523*p; v.freq_end = 1046*p;v.dur = 0.36f; v.gain = 0.13f; break;
    case SFX_QUEST:        v.freq = 523*p; v.freq_end = 1046*p;v.dur = 0.45f; v.gain = 0.16f; break;
    case SFX_COIN:         v.freq = 988*p; v.freq_end = 1318*p;v.dur = 0.22f; v.gain = 0.11f; break;
    case SFX_MUSIC_CHORD:  v.freq = 392*p; v.freq_end = 392*p; v.dur = 0.65f; v.gain = 0.09f; break;
    case SFX_TALK:         v.freq = 420*p; v.freq_end = 520*p; v.dur = 0.08f; v.gain = 0.07f; break;
    default: break;
    }
    voices[slot] = v;
}

static void *audio_thread_fn(void *arg) {
    (void)arg;
    static const float pentatonic[8] = {261.63f, 293.66f, 329.63f, 392.00f, 440.00f, 523.25f, 587.33f, 659.25f};
    Voice voices[MAX_VOICES];
    memset(voices, 0, sizeof(voices));

    float buf[512];
    float rain_lp = 0.0f;
    float bg_timer = 0.4f;
    uint32_t bg_step = 0;
    uint32_t nstate = 0x12345678u;

    while (g_running) {
        /* Drain queued SFX */
        pthread_mutex_lock(&g_lock);
        while (g_qhead != g_qtail) {
            PendingSfx ps = g_queue[g_qhead];
            g_qhead = (g_qhead + 1) & 31;
            trigger_voice(voices, (SfxId)ps.id, ps.jitter);
        }
        pthread_mutex_unlock(&g_lock);

        const float dt = 1.0f / (float)SAMPLE_RATE;
        for (int s = 0; s < 512; ++s) {
            float sample = 0.0f;
            /* Gentle cozy kalimba melody timer */
            bg_timer -= dt;
            if (bg_timer <= 0.0f) {
                bg_timer = g_music ? 0.34f : (g_dusk ? 1.15f : 0.78f);
                if (!g_muted) {
                    int note_i = (int)((bg_step * 3 + (bg_step >> 2)) & 7u);
                    float f = pentatonic[note_i] * (g_dusk ? 0.5f : 1.0f);
                    trigger_voice(voices, SFX_MUSIC_CHORD, (f / 392.0f) - 1.0f);
                }
                bg_step++;
            }

            /* Active voices (soft triangle + sine blend = warm kalimba/bell tone) */
            for (int i = 0; i < MAX_VOICES; ++i) {
                Voice *v = &voices[i];
                if (!v->active) continue;
                v->t += dt;
                if (v->t >= v->dur) { v->active = false; continue; }
                float u = v->t / v->dur;
                float env = sinf(fminf(u * 8.0f, 1.0f) * (float)M_PI * 0.5f) * expf(-u * 4.2f);
                float freq = v->freq + (v->freq_end - v->freq) * u;
                float ph = 6.2831853f * freq * v->t;
                float wave = sinf(ph) * 0.75f + sinf(ph * 2.0f) * 0.25f * (1.0f - u);
                if (v->id == SFX_WATER || v->id == SFX_BRUSH) {
                    nstate = nstate * 1664525u + 1013904223u;
                    float wn = ((float)(nstate >> 16) / 32768.0f) - 1.0f;
                    wave = wave * 0.55f + wn * 0.45f;
                }
                sample += wave * env * v->gain;
            }

            /* Soft filtered rain ambience */
            if (g_rain && !g_muted) {
                nstate = nstate * 1664525u + 1013904223u;
                float wn = ((float)(nstate >> 16) / 32768.0f) - 1.0f;
                rain_lp += (wn - rain_lp) * 0.08f;
                sample += rain_lp * 0.09f;
            }

            if (g_muted) sample = 0.0f;
            buf[s] = clampf(sample, -0.8f, 0.8f);
        }

        int err = 0;
        if (g_pa && pa_simple_write(g_pa, buf, sizeof(buf), &err) < 0) {
            break;
        }
    }
    return NULL;
}
#endif

void audio_init(void) {
#ifndef COZY_NO_AUDIO
    pa_sample_spec ss = {
        .format   = PA_SAMPLE_FLOAT32LE,
        .rate     = SAMPLE_RATE,
        .channels = 1,
    };
    int err = 0;
    g_pa = pa_simple_new(NULL, "Sunleaf Sanctuary", PA_STREAM_PLAYBACK,
                         NULL, "Cozy Audio", &ss, NULL, NULL, &err);
    if (!g_pa) return; /* silent fallback */
    g_running = true;
    pthread_create(&g_thread, NULL, audio_thread_fn, NULL);
#endif
}

void audio_shutdown(void) {
#ifndef COZY_NO_AUDIO
    if (g_running) {
        g_running = false;
        pthread_join(g_thread, NULL);
    }
    if (g_pa) {
        pa_simple_free(g_pa);
        g_pa = NULL;
    }
#endif
}

void audio_set_muted(bool muted) { g_muted = muted; }
bool audio_is_muted(void) { return g_muted; }
void audio_set_mood(bool raining, bool music_circle, bool dusk) {
    g_rain  = raining;
    g_music = music_circle;
    g_dusk  = dusk;
}

void audio_play_sfx(SfxId id, float pitch_jitter) {
#ifndef COZY_NO_AUDIO
    if (!g_running || g_muted) return;
    pthread_mutex_lock(&g_lock);
    int next = (g_qtail + 1) & 31;
    if (next != g_qhead) {
        g_queue[g_qtail] = (PendingSfx){ .id = (uint8_t)id, .jitter = pitch_jitter };
        g_qtail = next;
    }
    pthread_mutex_unlock(&g_lock);
#else
    (void)id; (void)pitch_jitter;
#endif
}
