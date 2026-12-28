/*
 * rat_audio.h -- Cute zero-asset procedural SFX + pizzicato stealth music synth
 * for CHEESE HEIST. Runs a lightweight PulseAudio-simple background mixing
 * thread when available; compiles cleanly to no-ops if -DRAT_NO_AUDIO is set.
 */
#ifndef RAT_AUDIO_H
#define RAT_AUDIO_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef enum RatSfx {
    RAT_SFX_PEW = 0,     /* bouncy toy cheese-blaster pop! */
    RAT_SFX_SNEAK_PEW,   /* chunky ambush bonk-pop + squeak! */
    RAT_SFX_SNEEZE,      /* comic cat ah-CHOO! */
    RAT_SFX_CAT_ALERT,   /* startled cat mreow?! */
    RAT_SFX_HIDE,        /* cozy cardboard thump-fwip */
    RAT_SFX_POP_OUT,     /* springy pop out */
    RAT_SFX_SQUEAK,      /* tiny adorable mouse squeek */
    RAT_SFX_CHEESE,      /* sparkling pickup ding-ding */
    RAT_SFX_BONK,        /* comic hit bonk */
    RAT_SFX_CAM,         /* soft camera click-whoosh */
    RAT_SFX_BOSS_ROAR,   /* deep comedic tuba-meow MROW-BWOOOM! */
    RAT_SFX_POWERUP,     /* sparkling happy 4-note ascending major arpeggio */
    RAT_SFX_DECOY,       /* silly wind-up toy ratchet tick-tick-whirr-squeak! */
    RAT_SFX_BUBBLE,      /* bloop-pop soap bubble! */
    RAT_SFX_BOING,       /* springy cartoon ricochet! */
    RAT_SFX_PEPPER,      /* punchy spicy pepper puff! */
    RAT_SFX_BUFF,        /* mystical purr chime! */
    RAT_SFX_BOWL,        /* tumbling bowling cat whoosh-thump! */
    RAT_SFX_CATNIP,      /* bubbly fizzy green catnip poof! */
    RAT_SFX_LASER,       /* playful sci-fi chirp-zap! */
    RAT_SFX_SLIP,        /* cartoon banana-peel slide whistle! */
    RAT_SFX_HEIST,       /* triumphant golden cheese jackpot fanfare! */
    RAT_SFX_FEVER,       /* joyful Cheddar Fever chime burst! */
} RatSfx;

#ifdef RAT_NO_AUDIO
static inline void rat_audio_init(void) {}
static inline void rat_audio_shutdown(void) {}
static inline void rat_audio_play(RatSfx sfx) { (void)sfx; }
static inline void rat_audio_set_tension(float tension) { (void)tension; }
static inline void rat_audio_toggle_mute(void) {}
static inline bool rat_audio_is_muted(void) { return false; }
#else

#include <pthread.h>
#include <pulse/error.h>
#include <pulse/simple.h>

#define RAT_SR           44100
#define RAT_CHUNK        512
#define RAT_MAX_VOICES   16
#define RAT_MUSIC_VOICES 8
#define RAT_MUSIC_STEPS  32

typedef struct RatVoice {
    bool     active;
    RatSfx   sfx;
    uint32_t sample;
    uint32_t duration;
    float    phase;
    float    gain;
    uint32_t rng;
} RatVoice;

typedef struct RatMusicVoice {
    bool     active;
    uint8_t  kind;       /* 0 = pizz bass, 1 = marimba/pizz melody, 2 = staccato stab, 3 = brush tick */
    uint32_t sample;
    uint32_t duration;
    float    freq;
    float    phase;
    float    gain;
    uint32_t rng;
} RatMusicVoice;

typedef struct RatAudioState {
    pa_simple      *pa;
    pthread_t       thread;
    pthread_mutex_t lock;
    bool            running;
    bool            ok;
    bool            muted;
    float           mute_env;
    float           tension_target;
    float           tension_cur;
    float           step_phase;
    uint32_t        step_idx;
    uint32_t        rng;
    RatVoice        voices[RAT_MAX_VOICES];
    RatMusicVoice   mvoices[RAT_MUSIC_VOICES];
} RatAudioState;

static RatAudioState g_rat_audio;

static float rat_aud_noise(uint32_t *st) {
    uint32_t x = *st;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    *st = x;
    return ((float)(x & 0xFFFFu) / 32767.5f) - 1.0f;
}

static void rat_aud_music_trigger(uint8_t kind, float freq, float gain, uint32_t dur_ms) {
    int slot = 0;
    uint32_t oldest = 0;
    for (int i = 0; i < RAT_MUSIC_VOICES; ++i) {
        if (!g_rat_audio.mvoices[i].active) { slot = i; break; }
        if (g_rat_audio.mvoices[i].sample >= oldest) {
            oldest = g_rat_audio.mvoices[i].sample;
            slot = i;
        }
    }
    RatMusicVoice *m = &g_rat_audio.mvoices[slot];
    m->active   = true;
    m->kind     = kind;
    m->sample   = 0;
    m->duration = (uint32_t)(RAT_SR * dur_ms / 1000u);
    m->freq     = freq;
    m->phase    = 0.0f;
    m->gain     = gain;
    m->rng      = g_rat_audio.rng = g_rat_audio.rng * 1664525u + 1013904223u;
}

static void rat_aud_music_step(uint32_t step, float tension) {
    /*
     * 32 eighth-note steps (4 bars of 4/4) in sneaky C minor / blues:
     * Classic walking pizzicato bass: C2, Eb2, F2, Gb2, G2, Eb2, D2, G2
     */
    static const float bass_line[RAT_MUSIC_STEPS] = {
        65.41f,  0.0f,  77.78f,  0.0f,  87.31f,  0.0f,  92.50f,  0.0f,
        98.00f,  0.0f,  77.78f,  0.0f,  73.42f,  0.0f,  98.00f,  0.0f,
        65.41f,  0.0f,  77.78f,  0.0f,  87.31f,  0.0f,  92.50f,  0.0f,
        98.00f,  0.0f,  77.78f,  0.0f,  73.42f,  0.0f,  98.00f,  0.0f,
    };
    /* Playful cheeky marimba/pizzicato melody bouncing lightly over the bass */
    static const float melody_line[RAT_MUSIC_STEPS] = {
        0.0f,   311.13f, 349.23f, 369.99f, 392.00f, 0.0f,    0.0f,   311.13f,
        0.0f,   293.66f, 0.0f,    261.63f, 293.66f, 0.0f,    392.00f, 0.0f,
        0.0f,   311.13f, 349.23f, 369.99f, 392.00f, 0.0f,    523.25f, 0.0f,
        466.16f, 0.0f,   392.00f, 369.99f, 349.23f, 311.13f, 293.66f, 0.0f,
    };
    /* Extra cheeky staccato stab frequencies (fade in with tension) */
    static const float stab_a[RAT_MUSIC_STEPS] = {
        0.0f, 0.0f, 0.0f, 311.13f, 0.0f, 369.99f, 0.0f, 392.00f,
        0.0f, 0.0f, 311.13f, 0.0f, 0.0f, 349.23f, 0.0f, 392.00f,
        0.0f, 0.0f, 0.0f, 311.13f, 0.0f, 369.99f, 0.0f, 523.25f,
        0.0f, 466.16f, 0.0f, 369.99f, 0.0f, 311.13f, 0.0f, 392.00f,
    };
    static const float stab_b[RAT_MUSIC_STEPS] = {
        0.0f, 0.0f, 0.0f, 392.00f, 0.0f, 523.25f, 0.0f, 466.16f,
        0.0f, 0.0f, 392.00f, 0.0f, 0.0f, 466.16f, 0.0f, 587.33f,
        0.0f, 0.0f, 0.0f, 392.00f, 0.0f, 523.25f, 0.0f, 622.25f,
        0.0f, 587.33f, 0.0f, 523.25f, 0.0f, 392.00f, 0.0f, 587.33f,
    };

    uint32_t s = step % RAT_MUSIC_STEPS;
    float bass = bass_line[s];
    if (bass > 0.0f) {
        rat_aud_music_trigger(0, bass, 0.88f, 290);
    } else if (tension > 0.45f) {
        /* Cheeky octave-up ghost pluck during panicked chase */
        float prev = bass_line[(s + RAT_MUSIC_STEPS - 1u) % RAT_MUSIC_STEPS];
        if (prev > 0.0f) {
            float ghost_gain = 0.28f * ((tension - 0.45f) / 0.55f);
            rat_aud_music_trigger(0, prev * 2.0f, ghost_gain, 120);
        }
    }

    float mel = melody_line[s];
    if (mel > 0.0f) {
        float mel_gain = 0.52f + 0.14f * tension;
        rat_aud_music_trigger(1, mel, mel_gain, 185);
    }

    if (tension > 0.15f && stab_a[s] > 0.0f) {
        float st = (tension - 0.15f) / 0.85f;
        float sg = 0.26f * st;
        rat_aud_music_trigger(2, stab_a[s], sg, 95);
        rat_aud_music_trigger(2, stab_b[s], sg * 0.78f, 88);
    }

    /* Soft tiptoe brush tick on off-beats (stronger when chasing) */
    if ((s & 1u) == 1u) {
        rat_aud_music_trigger(3, 1.0f, 0.09f + 0.12f * tension, 42);
    }
}

static float rat_aud_music_sample(RatMusicVoice *m) {
    const float twopi = 6.2831853f;
    float t = (float)m->sample / (float)RAT_SR;
    float freq = m->freq;
    float out = 0.0f;

    switch (m->kind) {
    case 0: {
        /* Plucky damped upright pizzicato bass (warm triangle/sine blend) */
        freq *= 1.0f + 0.048f * expf(-t * 58.0f);
        float env = expf(-t * 9.5f) * (1.0f - expf(-t * 320.0f));
        float tri = sinf(m->phase) - 0.11f * sinf(m->phase * 3.0f);
        float body = tri * 0.78f + 0.26f * sinf(m->phase * 2.0f) * expf(-t * 18.0f);
        out = body * env;
    } break;
    case 1: {
        /* Cozy marimba / pizzicato melody pluck */
        freq *= 1.0f + 0.018f * expf(-t * 85.0f);
        float env = expf(-t * 14.5f) * (1.0f - expf(-t * 480.0f));
        float over = 0.24f * sinf(m->phase * 2.0f) * expf(-t * 26.0f)
                   + 0.08f * sinf(m->phase * 4.0f) * expf(-t * 48.0f);
        out = (sinf(m->phase) * 0.85f + over) * env;
    } break;
    case 2: {
        /* Cheeky staccato pizzicato chase stab */
        float env = expf(-t * 28.0f) * (1.0f - expf(-t * 600.0f));
        float bright = sinf(m->phase) * 0.62f
                     + sinf(m->phase * 2.0f) * 0.28f
                     + sinf(m->phase * 3.0f) * 0.12f;
        out = bright * env;
    } break;
    case 3: {
        /* Tiny soft tiptoe brush click */
        float env = expf(-t * 85.0f) * (1.0f - expf(-t * 900.0f));
        out = rat_aud_noise(&m->rng) * env;
    } break;
    }

    m->phase += twopi * freq / (float)RAT_SR;
    if (m->phase > twopi) m->phase -= twopi;
    return out * m->gain;
}

static float rat_aud_sample(RatVoice *v) {
    float t  = (float)v->sample / (float)RAT_SR;
    float u  = (float)v->sample / (float)v->duration;
    float env = 0.0f;
    float freq = 440.0f;
    float out = 0.0f;
    const float twopi = 6.2831853f;

    switch (v->sfx) {
    case RAT_SFX_PEW: {
        /* Toy pop with bubbly downward chirp + light puff */
        freq = 760.0f * expf(-t * 14.0f) + 190.0f;
        env = expf(-t * 18.0f) * (1.0f - expf(-t * 320.0f));
        out = sinf(v->phase) * env * 0.65f + rat_aud_noise(&v->rng) * expf(-t * 34.0f) * 0.25f;
    } break;
    case RAT_SFX_SNEAK_PEW: {
        /* Fat ambush thump + cheeky squeak tail */
        freq = 520.0f * expf(-t * 10.0f) + 130.0f;
        float sub = sinf(v->phase) * expf(-t * 10.0f) * 0.72f;
        float sq_env = (t > 0.06f) ? expf(-(t - 0.06f) * 20.0f) : 0.0f;
        float sq = sinf(twopi * (1450.0f + 420.0f * sinf(t * 90.0f)) * t) * sq_env * 0.30f;
        out = sub + sq + rat_aud_noise(&v->rng) * expf(-t * 24.0f) * 0.28f;
    } break;
    case RAT_SFX_SNEEZE: {
        /* Funny cartoon ah-CHOO! (tiny inhale squeak + loud puff burst) */
        if (t < 0.09f) {
            float f = 620.0f + 1200.0f * (t / 0.09f);
            out = sinf(twopi * f * t) * sinf(3.14159f * (t / 0.09f)) * 0.22f;
        } else {
            float s = t - 0.09f;
            float n = rat_aud_noise(&v->rng);
            float burst = expf(-s * 11.0f) * (1.0f - expf(-s * 240.0f));
            float nasal = sinf(twopi * (340.0f * expf(-s * 5.0f) + 140.0f) * s) * expf(-s * 13.0f);
            out = n * burst * 0.58f + nasal * 0.28f;
        }
    } break;
    case RAT_SFX_CAT_ALERT: {
        /* Short startled upward meow-chirp */
        freq = 480.0f + 680.0f * sinf(fminf(u, 1.0f) * 2.2f);
        env = sinf(u * 3.14159f) * expf(-u * 1.4f);
        out = (sinf(v->phase) * 0.65f + sinf(v->phase * 2.0f) * 0.22f) * env * 0.42f;
    } break;
    case RAT_SFX_HIDE: {
        /* Soft woody cardboard thump */
        freq = 210.0f * expf(-t * 18.0f) + 75.0f;
        env = expf(-t * 22.0f) * (1.0f - expf(-t * 360.0f));
        out = sinf(v->phase) * env * 0.58f + rat_aud_noise(&v->rng) * expf(-t * 28.0f) * 0.18f;
    } break;
    case RAT_SFX_POP_OUT: {
        /* Springy cartoon bwoip! */
        freq = 240.0f + 640.0f * (u * u);
        env = (1.0f - u) * (1.0f - expf(-t * 250.0f));
        out = sinf(v->phase) * env * 0.48f;
    } break;
    case RAT_SFX_SQUEAK: {
        /* Adorable mouse squeek! */
        freq = 1650.0f + 520.0f * sinf(u * 3.14159f);
        env = sinf(u * 3.14159f) * 0.85f;
        out = (sinf(v->phase) * 0.78f + sinf(v->phase * 2.0f) * 0.14f) * env * 0.24f;
    } break;
    case RAT_SFX_CHEESE: {
        /* Sparkling 2-note ascending chime */
        float f = (t < 0.085f) ? 880.0f : 1318.5f;
        float lt = (t < 0.085f) ? t : (t - 0.085f);
        out = (sinf(twopi * f * t) + 0.28f * sinf(twopi * f * 2.0f * t)) * expf(-lt * 13.0f) * 0.30f;
    } break;
    case RAT_SFX_BONK: {
        /* Comic bonk + woozy boing */
        freq = 360.0f * expf(-t * 6.0f) + 95.0f + 35.0f * sinf(t * 48.0f);
        env = expf(-t * 7.5f) * (1.0f - expf(-t * 320.0f));
        out = (sinf(v->phase) * 0.75f + rat_aud_noise(&v->rng) * expf(-t * 35.0f) * 0.3f) * env * 0.65f;
    } break;
    case RAT_SFX_CAM: {
        /* Tiny soft shutter click */
        freq = 920.0f;
        env = expf(-t * 45.0f);
        out = (sinf(v->phase) * 0.35f + rat_aud_noise(&v->rng) * 0.30f) * env * 0.35f;
    } break;
    case RAT_SFX_BOSS_ROAR: {
        /* Deep comedic tuba-meow: MROW-BWOOOM! (~500ms) */
        if (t < 0.18f) {
            float m = t / 0.18f;
            freq = 120.0f + 135.0f * sinf(m * 3.14159f) - 25.0f * m;
            env = sinf(m * 3.14159f) * (1.0f - expf(-t * 90.0f));
            float meow = sinf(v->phase) * 0.56f
                       + sinf(v->phase * 2.0f) * 0.30f
                       + sinf(v->phase * 3.0f) * 0.18f;
            out = (meow + rat_aud_noise(&v->rng) * 0.16f) * env * 0.72f;
        } else {
            float s = t - 0.18f;
            freq = 132.0f * expf(-s * 4.5f) + 52.0f + 9.0f * sinf(s * 44.0f);
            env = expf(-s * 4.6f) * (1.0f - expf(-s * 110.0f));
            float brass = sinf(v->phase) * 0.62f
                        + sinf(v->phase * 2.0f) * 0.34f
                        + sinf(v->phase * 3.0f) * 0.18f;
            float driven = brass / (1.0f + 0.45f * fabsf(brass));
            out = (driven + rat_aud_noise(&v->rng) * expf(-s * 14.0f) * 0.14f) * env * 0.85f;
        }
    } break;
    case RAT_SFX_POWERUP: {
        /* Sparkling happy ascending 4-note major arpeggio: C5 E5 G5 C6 (~340ms) */
        static const float arp[4] = { 523.25f, 659.25f, 783.99f, 1046.50f };
        int note = (int)(t / 0.068f);
        if (note > 3) note = 3;
        float lt = t - (float)note * 0.068f;
        freq = arp[note] * (1.0f + (note == 3 ? 0.008f * sinf(t * 52.0f) : 0.0f));
        float dec = (note == 3) ? 10.5f : 16.0f;
        env = expf(-lt * dec) * (1.0f - expf(-lt * 420.0f));
        float chime = sinf(v->phase) * 0.72f
                    + sinf(v->phase * 2.0f) * 0.28f * expf(-lt * 18.0f)
                    + sinf(v->phase * 3.0f) * 0.14f * expf(-lt * 26.0f);
        out = chime * env * 0.56f;
    } break;
    case RAT_SFX_DECOY: {
        /* Silly wind-up toy ratchet: tick-tick-whirr-squeak! (~320ms) */
        if (t < 0.105f) {
            float period = 0.035f;
            float lt = fmodf(t, period);
            int idx = (int)(t / period);
            freq = 620.0f + (float)idx * 170.0f;
            env = expf(-lt * 120.0f) * (1.0f - expf(-lt * 900.0f));
            out = (sinf(v->phase) * 0.55f + rat_aud_noise(&v->rng) * 0.45f) * env * 0.58f;
        } else if (t < 0.215f) {
            float s = t - 0.105f;
            float m = s / 0.110f;
            freq = 330.0f + 460.0f * m;
            float rattle = 0.55f + 0.45f * sinf(twopi * 88.0f * s);
            env = sinf(m * 3.14159f);
            out = (sinf(v->phase) * 0.50f + rat_aud_noise(&v->rng) * 0.18f) * rattle * env * 0.42f;
        } else {
            float s = t - 0.215f;
            float m = fminf(s / 0.105f, 1.0f);
            freq = 1380.0f + 620.0f * sinf(m * 3.14159f);
            env = sinf(m * 3.14159f) * (1.0f - 0.2f * m);
            out = (sinf(v->phase) * 0.78f + sinf(v->phase * 2.0f) * 0.16f) * env * 0.36f;
        }
    } break;
    case RAT_SFX_BUBBLE: {
        float m = fminf(t / 0.18f, 1.0f);
        freq = 280.0f + 560.0f * m * m;
        env = sinf(m * 3.14159f) * expf(-t * 6.0f);
        out = sinf(v->phase) * env * 0.72f;
    } break;
    case RAT_SFX_BOING: {
        freq = 220.0f + 280.0f * sinf(t * 48.0f) * expf(-t * 6.0f) + 180.0f * t;
        env = expf(-t * 7.5f);
        out = (sinf(v->phase) * 0.78f + sinf(v->phase * 2.0f) * 0.22f) * env * 0.65f;
    } break;
    case RAT_SFX_PEPPER: {
        freq = 160.0f * expf(-t * 12.0f) + 75.0f;
        env = expf(-t * 14.0f);
        out = (sinf(v->phase) * 0.55f + rat_aud_noise(&v->rng) * 0.65f) * env * 0.80f;
    } break;
    case RAT_SFX_BUFF: {
        float m = fminf(t / 0.36f, 1.0f);
        freq = (t < 0.12f) ? 440.0f : (t < 0.24f ? 554.37f : 659.25f);
        env = sinf(m * 3.14159f);
        out = (sinf(v->phase) * 0.65f + sinf(v->phase * 2.0f) * 0.22f) * env * 0.48f;
    } break;
    case RAT_SFX_BOWL: {
        freq = 95.0f + 55.0f * expf(-t * 8.0f);
        env = expf(-t * 6.0f);
        out = (sinf(v->phase) * 0.72f + rat_aud_noise(&v->rng) * 0.26f) * env * 0.75f;
    } break;
    case RAT_SFX_CATNIP: {
        freq = 520.0f + 260.0f * sinf(t * 28.0f);
        env = sinf(fminf(t / 0.34f, 1.0f) * 3.14159f);
        out = (sinf(v->phase) * 0.45f + rat_aud_noise(&v->rng) * 0.35f * expf(-t * 6.0f)) * env * 0.62f;
    } break;
    case RAT_SFX_LASER: {
        freq = 1280.0f + 420.0f * sinf(t * 58.0f);
        env = expf(-t * 14.0f);
        out = sinf(v->phase) * env * 0.42f;
    } break;
    case RAT_SFX_SLIP: {
        float m = fminf(t / 0.26f, 1.0f);
        freq = 420.0f + 860.0f * sinf(m * 3.14159f);
        env = sinf(m * 3.14159f);
        out = sinf(v->phase) * env * 0.56f;
    } break;
    case RAT_SFX_HEIST: {
        static const float arp[5] = { 523.25f, 659.25f, 783.99f, 1046.50f, 1318.51f };
        int n = (int)(t / 0.085f); if (n > 4) n = 4;
        float lt = t - (float)n * 0.085f;
        freq = arp[n];
        env = expf(-lt * 10.0f) * (1.0f - expf(-lt * 380.0f));
        out = (sinf(v->phase) * 0.72f + sinf(v->phase * 2.0f) * 0.25f) * env * 0.62f;
    } break;
    case RAT_SFX_FEVER: {
        static const float arp[4] = { 659.25f, 783.99f, 987.77f, 1318.51f };
        int n = (int)(t / 0.065f); if (n > 3) n = 3;
        float lt = t - (float)n * 0.065f;
        freq = arp[n] * (1.0f + 0.015f * sinf(t * 48.0f));
        env = expf(-lt * 9.0f);
        out = (sinf(v->phase) * 0.68f + sinf(v->phase * 2.0f) * 0.28f) * env * 0.62f;
    } break;
    }

    v->phase += twopi * freq / (float)RAT_SR;
    if (v->phase > twopi) v->phase -= twopi;
    return out * v->gain;
}

static void *rat_audio_thread(void *arg) {
    (void)arg;
    int16_t buf[RAT_CHUNK];
    while (1) {
        pthread_mutex_lock(&g_rat_audio.lock);
        bool keep = g_rat_audio.running;
        if (!keep) {
            pthread_mutex_unlock(&g_rat_audio.lock);
            break;
        }
        for (int i = 0; i < RAT_CHUNK; ++i) {
            /* Smoothly slew tension and mute gain to guarantee zero clicks */
            g_rat_audio.tension_cur += (g_rat_audio.tension_target - g_rat_audio.tension_cur) * 0.00018f;
            float mute_target = g_rat_audio.muted ? 0.0f : 1.0f;
            g_rat_audio.mute_env += (mute_target - g_rat_audio.mute_env) * 0.0022f;

            /* Dynamic eighth-note sequencer: 112 BPM sneaky -> 168 BPM panicked chase */
            float tcur = g_rat_audio.tension_cur;
            float bpm = 112.0f + tcur * 56.0f;
            float swing = 0.14f * (1.0f - 0.55f * tcur);
            float step_mul = ((g_rat_audio.step_idx & 1u) == 0u) ? (1.0f + swing) : (1.0f - swing);
            float steps_per_sec = (bpm / 30.0f) / step_mul;
            g_rat_audio.step_phase += steps_per_sec / (float)RAT_SR;
            if (g_rat_audio.step_phase >= 1.0f) {
                g_rat_audio.step_phase -= 1.0f;
                rat_aud_music_step(g_rat_audio.step_idx, tcur);
                g_rat_audio.step_idx = (g_rat_audio.step_idx + 1u) % RAT_MUSIC_STEPS;
            }

            float music_mix = 0.0f;
            for (int m = 0; m < RAT_MUSIC_VOICES; ++m) {
                RatMusicVoice *mv = &g_rat_audio.mvoices[m];
                if (!mv->active) continue;
                music_mix += rat_aud_music_sample(mv);
                mv->sample++;
                if (mv->sample >= mv->duration) mv->active = false;
            }

            float sfx_mix = 0.0f;
            for (int v = 0; v < RAT_MAX_VOICES; ++v) {
                RatVoice *vc = &g_rat_audio.voices[v];
                if (!vc->active) continue;
                sfx_mix += rat_aud_sample(vc);
                vc->sample++;
                if (vc->sample >= vc->duration) vc->active = false;
            }

            float mix = (sfx_mix + music_mix * 0.24f) * g_rat_audio.mute_env;
            if (mix > 0.92f) mix = 0.92f;
            if (mix < -0.92f) mix = -0.92f;
            buf[i] = (int16_t)(mix * 28000.0f);
        }
        pthread_mutex_unlock(&g_rat_audio.lock);

        int err = 0;
        if (pa_simple_write(g_rat_audio.pa, buf, sizeof(buf), &err) < 0) {
            break;
        }
    }
    return NULL;
}

static inline void rat_audio_init(void) {
    if (getenv("RAT_TEST_FRAMES")) return; /* skip audio device in automated tests */
    memset(&g_rat_audio, 0, sizeof(g_rat_audio));
    g_rat_audio.rng = 0xC4E5E991u;
    g_rat_audio.mute_env = 1.0f;
    g_rat_audio.step_phase = 1.0f; /* trigger beat 0 immediately */
    pa_sample_spec ss = {
        .format   = PA_SAMPLE_S16LE,
        .rate     = RAT_SR,
        .channels = 1,
    };
    pa_buffer_attr ba = {
        .maxlength = (uint32_t)-1,
        .tlength   = RAT_CHUNK * 4 * sizeof(int16_t),
        .prebuf    = (uint32_t)-1,
        .minreq    = (uint32_t)-1,
        .fragsize  = (uint32_t)-1,
    };
    int err = 0;
    g_rat_audio.pa = pa_simple_new(NULL, "CHEESE HEIST", PA_STREAM_PLAYBACK, NULL,
                                   "sfx", &ss, NULL, &ba, &err);
    if (!g_rat_audio.pa) return;

    pthread_mutex_init(&g_rat_audio.lock, NULL);
    g_rat_audio.running = true;
    g_rat_audio.ok = true;
    pthread_create(&g_rat_audio.thread, NULL, rat_audio_thread, NULL);
}

static inline void rat_audio_shutdown(void) {
    if (!g_rat_audio.ok) return;
    pthread_mutex_lock(&g_rat_audio.lock);
    g_rat_audio.running = false;
    pthread_mutex_unlock(&g_rat_audio.lock);
    pthread_join(g_rat_audio.thread, NULL);
    pa_simple_drain(g_rat_audio.pa, NULL);
    pa_simple_free(g_rat_audio.pa);
    pthread_mutex_destroy(&g_rat_audio.lock);
    g_rat_audio.ok = false;
}

static inline void rat_audio_set_tension(float tension) {
    if (tension < 0.0f) tension = 0.0f;
    if (tension > 1.0f) tension = 1.0f;
    if (!g_rat_audio.ok) {
        g_rat_audio.tension_target = tension;
        return;
    }
    pthread_mutex_lock(&g_rat_audio.lock);
    g_rat_audio.tension_target = tension;
    pthread_mutex_unlock(&g_rat_audio.lock);
}

static inline void rat_audio_toggle_mute(void) {
    if (!g_rat_audio.ok) {
        g_rat_audio.muted = !g_rat_audio.muted;
        return;
    }
    pthread_mutex_lock(&g_rat_audio.lock);
    g_rat_audio.muted = !g_rat_audio.muted;
    pthread_mutex_unlock(&g_rat_audio.lock);
}

static inline bool rat_audio_is_muted(void) {
    if (!g_rat_audio.ok) return g_rat_audio.muted;
    pthread_mutex_lock(&g_rat_audio.lock);
    bool m = g_rat_audio.muted;
    pthread_mutex_unlock(&g_rat_audio.lock);
    return m;
}

static inline void rat_audio_play(RatSfx sfx) {
    if (!g_rat_audio.ok) return;
    uint32_t dur_ms = 160;
    float gain = 0.85f;
    switch (sfx) {
    case RAT_SFX_PEW:       dur_ms = 140; gain = 0.80f; break;
    case RAT_SFX_SNEAK_PEW: dur_ms = 240; gain = 0.95f; break;
    case RAT_SFX_SNEEZE:    dur_ms = 360; gain = 0.92f; break;
    case RAT_SFX_CAT_ALERT: dur_ms = 190; gain = 0.65f; break;
    case RAT_SFX_HIDE:      dur_ms = 160; gain = 0.78f; break;
    case RAT_SFX_POP_OUT:   dur_ms = 150; gain = 0.72f; break;
    case RAT_SFX_SQUEAK:    dur_ms = 120; gain = 0.65f; break;
    case RAT_SFX_CHEESE:    dur_ms = 280; gain = 0.72f; break;
    case RAT_SFX_BONK:      dur_ms = 300; gain = 0.92f; break;
    case RAT_SFX_CAM:       dur_ms = 80;  gain = 0.55f; break;
    case RAT_SFX_BOSS_ROAR: dur_ms = 500; gain = 0.96f; break;
    case RAT_SFX_POWERUP:   dur_ms = 340; gain = 0.78f; break;
    case RAT_SFX_DECOY:     dur_ms = 320; gain = 0.80f; break;
    case RAT_SFX_BUBBLE:    dur_ms = 180; gain = 0.75f; break;
    case RAT_SFX_BOING:     dur_ms = 240; gain = 0.68f; break;
    case RAT_SFX_PEPPER:    dur_ms = 220; gain = 0.85f; break;
    case RAT_SFX_BUFF:      dur_ms = 360; gain = 0.66f; break;
    case RAT_SFX_BOWL:      dur_ms = 280; gain = 0.82f; break;
    case RAT_SFX_CATNIP:    dur_ms = 340; gain = 0.72f; break;
    case RAT_SFX_LASER:     dur_ms = 140; gain = 0.50f; break;
    case RAT_SFX_SLIP:      dur_ms = 260; gain = 0.65f; break;
    case RAT_SFX_HEIST:     dur_ms = 480; gain = 0.86f; break;
    case RAT_SFX_FEVER:     dur_ms = 360; gain = 0.80f; break;
    }

    pthread_mutex_lock(&g_rat_audio.lock);
    if (g_rat_audio.muted) {
        pthread_mutex_unlock(&g_rat_audio.lock);
        return;
    }
    int slot = 0;
    uint32_t oldest = 0;
    for (int i = 0; i < RAT_MAX_VOICES; ++i) {
        if (!g_rat_audio.voices[i].active) { slot = i; break; }
        if (g_rat_audio.voices[i].sample >= oldest) { oldest = g_rat_audio.voices[i].sample; slot = i; }
    }
    RatVoice *v = &g_rat_audio.voices[slot];
    v->active   = true;
    v->sfx      = sfx;
    v->sample   = 0;
    v->duration = (uint32_t)(RAT_SR * dur_ms / 1000u);
    v->phase    = 0.0f;
    v->gain     = gain;
    v->rng      = g_rat_audio.rng = g_rat_audio.rng * 1664525u + 1013904223u;
    pthread_mutex_unlock(&g_rat_audio.lock);
}

#endif /* RAT_NO_AUDIO */
#endif /* RAT_AUDIO_H */
