#include "game.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef COZY_NO_AUDIO
#include <pthread.h>
#include <pulse/simple.h>
#include <pulse/error.h>
#endif

#define SV_AUDIO_RATE  44100
#define SV_AUDIO_BUF   512
#define SV_MAX_VOICES  16

typedef struct SvVoice {
    bool  active;
    float freq;
    float freq_end;
    float phase;
    float env;
    float decay;
    float amp;
    int   kind; /* 0=kalimba sine, 1=soft wood click, 2=bell */
} SvVoice;

struct SvAudioState {
#ifndef COZY_NO_AUDIO
    pa_simple       *pa;
    pthread_t        thread;
    pthread_mutex_t  mtx;
    volatile int     running;
#endif
    SvVoice          voices[SV_MAX_VOICES];
    float            dusk;
    bool             muted;
    uint32_t         sample_idx;
    float            note_timer;
    uint32_t         rng;
};

#ifndef COZY_NO_AUDIO
static float a_rng(SvAudioState *a) {
    uint32_t x = a->rng ? a->rng : 0x12345678u;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    a->rng = x;
    return (float)(x & 0xFFFFu) / 65535.0f;
}

static void trigger_voice(SvAudioState *a, float freq, float freq_end, float decay, float amp, int kind) {
    for (int i = 0; i < SV_MAX_VOICES; ++i) {
        if (!a->voices[i].active) {
            a->voices[i].active = true;
            a->voices[i].freq = freq;
            a->voices[i].freq_end = freq_end;
            a->voices[i].phase = 0.0f;
            a->voices[i].env = 1.0f;
            a->voices[i].decay = decay;
            a->voices[i].amp = amp;
            a->voices[i].kind = kind;
            return;
        }
    }
}

static void trigger_sfx_locked(SvAudioState *a, SvSfx sfx) {
    switch (sfx) {
        case SFX_PLACE:
            trigger_voice(a, 240.0f, 150.0f, 22.0f, 0.14f, 1);
            trigger_voice(a, 523.25f, 523.25f, 12.0f, 0.05f, 0);
            break;
        case SFX_REMOVE:
            trigger_voice(a, 180.0f, 100.0f, 18.0f, 0.12f, 1);
            break;
        case SFX_CRAFT:
            trigger_voice(a, 659.25f, 659.25f, 9.0f, 0.05f, 0);
            trigger_voice(a, 987.77f, 987.77f, 7.5f, 0.03f, 2);
            break;
        case SFX_SERVE:
            trigger_voice(a, 523.25f, 523.25f, 5.5f, 0.08f, 2);
            trigger_voice(a, 659.25f, 659.25f, 5.0f, 0.07f, 2);
            trigger_voice(a, 783.99f, 783.99f, 4.2f, 0.06f, 2);
            break;
        case SFX_CHECKIN:
            trigger_voice(a, 440.0f, 440.0f, 8.0f, 0.04f, 0);
            trigger_voice(a, 554.37f, 554.37f, 7.0f, 0.035f, 0);
            break;
        case SFX_BUILD_HOTEL:
            trigger_voice(a, 392.0f, 392.0f, 2.8f, 0.09f, 2);
            trigger_voice(a, 493.88f, 493.88f, 2.6f, 0.08f, 2);
            trigger_voice(a, 587.33f, 587.33f, 2.2f, 0.08f, 2);
            trigger_voice(a, 783.99f, 783.99f, 1.9f, 0.07f, 2);
            break;
        case SFX_DAWN:
            trigger_voice(a, 293.66f, 293.66f, 2.0f, 0.06f, 2);
            trigger_voice(a, 440.00f, 440.00f, 1.8f, 0.05f, 2);
            trigger_voice(a, 587.33f, 587.33f, 1.5f, 0.05f, 2);
            break;
        case SFX_ERROR:
            trigger_voice(a, 200.0f, 165.0f, 12.0f, 0.09f, 1);
            break;
        default: break;
    }
}

static void *audio_thread(void *arg) {
    SvAudioState *a = (SvAudioState *)arg;
    int16_t pcm[SV_AUDIO_BUF * 2];
    static const float kScale[] = {
        261.63f, 293.66f, 329.63f, 392.00f, 440.00f, 523.25f, 587.33f, 659.25f
    };

    while (a->running) {
        pthread_mutex_lock(&a->mtx);
        bool muted = a->muted;
        float dusk = a->dusk;
        for (int i = 0; i < SV_AUDIO_BUF; ++i) {
            float dt = 1.0f / (float)SV_AUDIO_RATE;
            a->note_timer -= dt;
            if (a->note_timer <= 0.0f) {
                a->note_timer = 1.8f + a_rng(a) * 2.2f;
                float n = kScale[(int)(a_rng(a) * 8.0f) & 7];
                if (!muted) trigger_voice(a, n, n, 1.4f + a_rng(a) * 0.8f, 0.026f, 0);
            }

            float sample = 0.0f;
            if (!muted) {
                for (int v = 0; v < SV_MAX_VOICES; ++v) {
                    SvVoice *vc = &a->voices[v];
                    if (!vc->active) continue;
                    vc->phase += vc->freq * dt * 6.2831853f;
                    vc->freq += (vc->freq_end - vc->freq) * dt * 6.0f;
                    vc->env -= vc->env * vc->decay * dt;
                    if (vc->env < 0.001f) { vc->active = false; continue; }

                    float w = 0.0f;
                    if (vc->kind == 0) {
                        w = sinf(vc->phase) + 0.16f * sinf(vc->phase * 2.0f);
                    } else if (vc->kind == 1) {
                        w = sinf(vc->phase) * 0.8f;
                    } else {
                        w = sinf(vc->phase) + 0.28f * sinf(vc->phase * 2.76f) * vc->env;
                    }
                    sample += w * vc->env * vc->amp;
                }

                /* Subtle dusk cricket/breeze ambience */
                float t = (float)a->sample_idx * dt;
                float breeze = sinf(t * 0.55f) * 0.5f + 0.5f;
                float cricket = (dusk > 0.3f)
                    ? sinf(t * 2.0f * 3.14159f * 4200.0f) * fmaxf(0.0f, sinf(t * 26.0f)) * dusk * 0.006f
                    : 0.0f;
                sample += cricket * breeze;
            }
            a->sample_idx++;
            if (sample > 0.85f) sample = 0.85f;
            if (sample < -0.85f) sample = -0.85f;
            int16_t s16 = (int16_t)(sample * 32767.0f);
            pcm[i * 2 + 0] = s16;
            pcm[i * 2 + 1] = s16;
        }
        pthread_mutex_unlock(&a->mtx);

        int err = 0;
        pa_simple_write(a->pa, pcm, sizeof(pcm), &err);
    }
    return NULL;
}
#endif

SvAudioState *sv_audio_start(void) {
#ifndef COZY_NO_AUDIO
    SvAudioState *a = (SvAudioState *)calloc(1, sizeof(*a));
    if (!a) return NULL;
    a->rng = 0xC0FFEE11u;
    a->note_timer = 0.8f;

    pa_sample_spec ss;
    ss.format = PA_SAMPLE_S16LE;
    ss.rate = SV_AUDIO_RATE;
    ss.channels = 2;

    int err = 0;
    a->pa = pa_simple_new(NULL, "Sunbeam Vale", PA_STREAM_PLAYBACK, NULL,
                          "cozy-audio", &ss, NULL, NULL, &err);
    if (!a->pa) {
        free(a);
        return NULL;
    }
    pthread_mutex_init(&a->mtx, NULL);
    a->running = 1;
    if (pthread_create(&a->thread, NULL, audio_thread, a) != 0) {
        pa_simple_free(a->pa);
        pthread_mutex_destroy(&a->mtx);
        free(a);
        return NULL;
    }
    return a;
#else
    return NULL;
#endif
}

void sv_audio_stop(SvAudioState *a) {
#ifndef COZY_NO_AUDIO
    if (!a) return;
    a->running = 0;
    pthread_join(a->thread, NULL);
    pa_simple_free(a->pa);
    pthread_mutex_destroy(&a->mtx);
    free(a);
#else
    (void)a;
#endif
}

void sv_audio_play(SvAudioState *a, SvSfx sfx) {
#ifndef COZY_NO_AUDIO
    if (!a || sfx == SFX_NONE) return;
    pthread_mutex_lock(&a->mtx);
    if (!a->muted) trigger_sfx_locked(a, sfx);
    pthread_mutex_unlock(&a->mtx);
#else
    (void)a; (void)sfx;
#endif
}

void sv_audio_set_params(SvAudioState *a, float dusk, bool muted) {
#ifndef COZY_NO_AUDIO
    if (!a) return;
    pthread_mutex_lock(&a->mtx);
    a->dusk = dusk;
    a->muted = muted;
    pthread_mutex_unlock(&a->mtx);
#else
    (void)a; (void)dusk; (void)muted;
#endif
}
