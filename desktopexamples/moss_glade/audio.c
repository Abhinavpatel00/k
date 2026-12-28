#include "game.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef COZY_NO_AUDIO
#include <pthread.h>
#include <pulse/simple.h>
#include <pulse/error.h>
#endif

#define MG_SR 44100
#define MG_MAX_VOICES 16

typedef struct MgVoice {
    float freq;
    float phase;
    float age;
    float dur;
    float amp;
    uint8_t kind; /* 0 = chime, 1 = stone thump, 2 = leaf rustle, 3 = pop */
    uint8_t alive;
} MgVoice;

struct MgAudio {
#ifndef COZY_NO_AUDIO
    pa_simple      *pa;
    pthread_t       thread;
    pthread_mutex_t lock;
    volatile int    running;
    volatile int    muted;
    MgVoice         voices[MG_MAX_VOICES];
    uint32_t        rng;
#else
    int dummy;
#endif
};

#ifndef COZY_NO_AUDIO
static float a_noise(uint32_t *s) {
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    return ((float)(*s & 0xFFFFu) / 32768.0f) - 1.0f;
}

static void *audio_thread(void *arg) {
    MgAudio *a = (MgAudio *)arg;
    int16_t buf[512];
    const float inv_sr = 1.0f / (float)MG_SR;
    float amb_phase = 0.0f;

    while (a->running) {
        pthread_mutex_lock(&a->lock);
        for (int n = 0; n < 512; ++n) {
            float sample = 0.0f;
            /* Whisper-soft pastoral breeze bed */
            amb_phase += 0.00025f;
            float breeze = (sinf(amb_phase) * 0.5f + 0.5f) * 0.008f;
            sample += a_noise(&a->rng) * breeze;

            for (int v = 0; v < MG_MAX_VOICES; ++v) {
                MgVoice *vc = &a->voices[v];
                if (!vc->alive) continue;
                vc->age += inv_sr;
                if (vc->age >= vc->dur) { vc->alive = 0; continue; }
                float u = vc->age / vc->dur;
                float env = 0.0f;
                if (vc->kind == 0) {
                    /* Soft kalimba/harp chime */
                    env = (1.0f - expf(-vc->age * 160.0f)) * expf(-vc->age * 5.8f);
                    float s1 = sinf(vc->phase);
                    float s2 = sinf(vc->phase * 2.0f) * 0.25f * expf(-vc->age * 12.0f);
                    sample += (s1 + s2) * env * vc->amp;
                    vc->phase += 2.0f * MG_PI * vc->freq * inv_sr;
                } else if (vc->kind == 1) {
                    /* Warm wooden/stone cozy thump */
                    env = (1.0f - expf(-vc->age * 220.0f)) * expf(-vc->age * 18.0f);
                    float f = vc->freq * (1.0f + 0.35f * (1.0f - u));
                    sample += (sinf(vc->phase) * 0.78f + a_noise(&a->rng) * 0.14f) * env * vc->amp;
                    vc->phase += 2.0f * MG_PI * f * inv_sr;
                } else if (vc->kind == 2) {
                    /* Gentle leaf/blossom rustle */
                    env = sinf(u * MG_PI) * expf(-u * 1.4f);
                    sample += (a_noise(&a->rng) * 0.45f + sinf(vc->phase) * 0.25f) * env * vc->amp;
                    vc->phase += 2.0f * MG_PI * vc->freq * inv_sr;
                } else {
                    /* Airy bubble pop */
                    env = expf(-vc->age * 26.0f);
                    float f = vc->freq * (0.75f + 0.75f * u);
                    sample += sinf(vc->phase) * env * vc->amp;
                    vc->phase += 2.0f * MG_PI * f * inv_sr;
                }
            }
            if (a->muted) sample = 0.0f;
            if (sample > 0.92f) sample = 0.92f;
            if (sample < -0.92f) sample = -0.92f;
            buf[n] = (int16_t)(sample * 32767.0f);
        }
        pthread_mutex_unlock(&a->lock);

        int err = 0;
        if (pa_simple_write(a->pa, buf, sizeof(buf), &err) < 0) break;
    }
    return NULL;
}

static void spawn_voice(MgAudio *a, float freq, float dur, float amp, uint8_t kind) {
    for (int i = 0; i < MG_MAX_VOICES; ++i) {
        if (!a->voices[i].alive) {
            a->voices[i].freq = freq;
            a->voices[i].phase = 0.0f;
            a->voices[i].age = 0.0f;
            a->voices[i].dur = dur;
            a->voices[i].amp = amp;
            a->voices[i].kind = kind;
            a->voices[i].alive = 1;
            return;
        }
    }
}
#endif

MgAudio *mg_audio_create(void) {
    MgAudio *a = (MgAudio *)calloc(1, sizeof(MgAudio));
    if (!a) return NULL;
#ifndef COZY_NO_AUDIO
    static const pa_sample_spec ss = {
        .format = PA_SAMPLE_S16LE,
        .rate = MG_SR,
        .channels = 1
    };
    int err = 0;
    a->pa = pa_simple_new(NULL, "Mossglade", PA_STREAM_PLAYBACK, NULL, "sfx", &ss, NULL, NULL, &err);
    if (!a->pa) {
        free(a);
        return NULL;
    }
    a->rng = 0x517cc1b7u;
    a->running = 1;
    pthread_mutex_init(&a->lock, NULL);
    pthread_create(&a->thread, NULL, audio_thread, a);
#endif
    return a;
}

void mg_audio_destroy(MgAudio *a) {
    if (!a) return;
#ifndef COZY_NO_AUDIO
    a->running = 0;
    pthread_join(a->thread, NULL);
    pthread_mutex_destroy(&a->lock);
    if (a->pa) pa_simple_free(a->pa);
#endif
    free(a);
}

void mg_audio_pump(MgAudio *a, MgGame *g) {
    if (!a) return;
#ifndef COZY_NO_AUDIO
    a->muted = g->muted ? 1 : 0;
    if (g->sfx_tail == g->sfx_head) return;
    pthread_mutex_lock(&a->lock);
    while (g->sfx_tail != g->sfx_head) {
        MgSfxEvent ev = g->sfx_q[g->sfx_tail];
        g->sfx_tail = (g->sfx_tail + 1) % MG_MAX_SFX;
        float p = ev.pitch > 0.1f ? ev.pitch : 1.0f;
        switch (ev.kind) {
            case SFX_STONE: spawn_voice(a, 145.0f * p, 0.14f, 0.16f, 1); break;
            case SFX_ROOF:
                spawn_voice(a, 128.0f, 0.18f, 0.18f, 1);
                spawn_voice(a, 392.0f * p, 0.65f, 0.10f, 0);
                break;
            case SFX_ARCH:
                spawn_voice(a, 165.0f, 0.16f, 0.16f, 1);
                spawn_voice(a, 523.25f * p, 0.72f, 0.11f, 0);
                break;
            case SFX_LEAF:
                spawn_voice(a, 587.33f * p, 0.22f, 0.08f, 2);
                spawn_voice(a, 659.25f * p, 0.40f, 0.05f, 0);
                break;
            case SFX_POP:   spawn_voice(a, 240.0f * p, 0.12f, 0.13f, 3); break;
            case SFX_CHIME: spawn_voice(a, 523.25f * p, 0.90f, 0.12f, 0); break;
            default: break;
        }
    }
    pthread_mutex_unlock(&a->lock);
#else
    g->sfx_tail = g->sfx_head;
#endif
}
