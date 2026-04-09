/*
 * Putty — Two-oscillator subtractive synth with wave morphing
 *
 * Session 1: single monophonic voice.
 * OSC1 + OSC2 → Filter (4-pole ladder) → Amp envelope → output
 *
 * Filter and envelope adapted from HUSH ONE (MIT, charlesvestal).
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host/plugin_api_v1.h"

/* ================================================================== */
/*  Utility                                                            */
/* ================================================================== */

static float clampf(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int clamp_int(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* ================================================================== */
/*  Envelope (adapted from HUSH ONE sh101_env)                         */
/* ================================================================== */

typedef enum {
    ENV_IDLE = 0, ENV_ATTACK, ENV_DECAY, ENV_SUSTAIN, ENV_RELEASE
} env_stage_t;

typedef struct {
    float sample_rate;
    float attack_s, decay_s, sustain, release_s;
    float value;
    float velocity;
    env_stage_t stage;
} putty_env_t;

static void env_init(putty_env_t *e, float sr) {
    memset(e, 0, sizeof(*e));
    e->sample_rate = sr;
    e->attack_s = 0.005f;
    e->decay_s = 0.2f;
    e->sustain = 0.7f;
    e->release_s = 0.3f;
    e->velocity = 1.0f;
}

static void env_set_adsr(putty_env_t *e, float a, float d, float s, float r) {
    e->attack_s  = clampf(a, 0.001f, 8.0f);
    e->decay_s   = clampf(d, 0.001f, 8.0f);
    e->sustain   = clampf(s, 0.0f, 1.0f);
    e->release_s = clampf(r, 0.001f, 8.0f);
}

static void env_gate_on(putty_env_t *e, float vel) {
    e->velocity = clampf(vel, 0.0f, 1.0f);
    e->stage = ENV_ATTACK;
}

static void env_gate_off(putty_env_t *e) {
    e->stage = ENV_RELEASE;
}

static float env_process(putty_env_t *e) {
    float target, coeff;
    switch (e->stage) {
        case ENV_ATTACK:
            target = e->velocity;
            coeff = 1.0f / (e->attack_s * e->sample_rate);
            e->value += (target - e->value) * coeff * 1.8f;
            if (e->value >= target - 0.001f) {
                e->value = target;
                e->stage = ENV_DECAY;
            }
            break;
        case ENV_DECAY:
            target = e->sustain * e->velocity;
            coeff = 1.0f / (e->decay_s * e->sample_rate);
            e->value += (target - e->value) * coeff * 2.0f;
            if (e->value <= target + 0.001f) {
                e->value = target;
                e->stage = ENV_SUSTAIN;
            }
            break;
        case ENV_SUSTAIN:
            e->value = e->sustain * e->velocity;
            break;
        case ENV_RELEASE:
            coeff = 1.0f / (e->release_s * e->sample_rate);
            e->value += (0.0f - e->value) * coeff * 2.0f;
            if (e->value <= 0.0001f) {
                e->value = 0.0f;
                e->stage = ENV_IDLE;
            }
            break;
        case ENV_IDLE:
        default:
            e->value = 0.0f;
            break;
    }
    return clampf(e->value, 0.0f, 1.0f);
}

/* ================================================================== */
/*  Filter (adapted from HUSH ONE sh101_filter — 4-pole ladder)        */
/* ================================================================== */

typedef struct {
    float sample_rate;
    float g;
    float y1, y2, y3, y4;
} putty_filter_t;

static void filter_init(putty_filter_t *f, float sr) {
    memset(f, 0, sizeof(*f));
    f->sample_rate = sr;
    f->g = 0.05f;
}

static void filter_set_freq(putty_filter_t *f, float cutoff_hz) {
    cutoff_hz = clampf(cutoff_hz, 20.0f, 18000.0f);
    float wc = 2.0f * 3.14159265359f * cutoff_hz / f->sample_rate;
    f->g = clampf(wc, 0.0005f, 0.35f);
}

static float filter_sat(float x) { return tanhf(1.5f * x); }
static float filter_stage_sat(float x) { return x - 0.06f * x * x * x; }

static float filter_process(putty_filter_t *f, float in, float resonance) {
    float res = clampf(resonance, 0.0f, 1.2f);
    float input_gain = 1.0f - 0.22f * res;
    float fb_coeff = 1.20f;
    if (res > 1.0f) fb_coeff += (res - 1.0f) * 12.0f;
    float fb = (fb_coeff * res) * (f->y4 - 0.15f * f->y3);
    float x = filter_sat((in * input_gain - fb) * 1.3f);

    f->y1 += f->g * (x - f->y1);  f->y1 = filter_stage_sat(f->y1);
    f->y2 += f->g * (f->y1 - f->y2); f->y2 = filter_stage_sat(f->y2);
    f->y3 += f->g * (f->y2 - f->y3); f->y3 = filter_stage_sat(f->y3);
    f->y4 += f->g * (f->y3 - f->y4);
    return f->y4;
}

/* ================================================================== */
/*  Oscillator — PolyBLEP bandlimited waveforms                       */
/* ================================================================== */

static float polyblep(float t, float dt) {
    if (t < dt) {
        t /= dt;
        return t + t - t * t - 1.0f;
    }
    if (t > 1.0f - dt) {
        t = (t - 1.0f) / dt;
        return t * t + t + t + 1.0f;
    }
    return 0.0f;
}

typedef struct {
    float phase;
    float sample_rate;
} putty_osc_t;

static void osc_init(putty_osc_t *o, float sr) {
    o->phase = 0.0f;
    o->sample_rate = sr;
}

/* Render one sample. Returns value in roughly [-1, 1].
   waveform: 0=sine, 1=triangle, 2=saw, 3=square(pulse)
   pw: pulse width for square (0.05–0.95)
   Crossfade between waveforms using wf_frac (0–1 blend from wf to wf+1). */
static float osc_render(putty_osc_t *o, float freq_hz, int waveform,
                        float pw, float wf_frac, int waveform_next, float pw_next) {
    float dt = freq_hz / o->sample_rate;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.45f) dt = 0.45f;

    o->phase += dt;
    if (o->phase >= 1.0f) o->phase -= 1.0f;
    float p = o->phase;

    /* Generate primary waveform */
    float out_a = 0.0f;
    switch (waveform) {
        case 0: /* sine */
            out_a = sinf(p * 6.28318530718f);
            break;
        case 1: /* triangle */
            out_a = (p < 0.5f) ? (4.0f * p - 1.0f) : (3.0f - 4.0f * p);
            break;
        case 2: /* saw */
            out_a = 2.0f * p - 1.0f - polyblep(p, dt);
            break;
        case 3: { /* square/pulse */
            float w = clampf(pw, 0.05f, 0.95f);
            float sq = (p < w) ? 1.0f : -1.0f;
            sq += polyblep(p, dt);
            float p2 = p - w;
            if (p2 < 0.0f) p2 += 1.0f;
            sq -= polyblep(p2, dt);
            out_a = sq;
            break;
        }
    }

    if (wf_frac < 0.001f) return out_a;

    /* Generate secondary waveform for crossfade */
    float out_b = 0.0f;
    switch (waveform_next) {
        case 0:
            out_b = sinf(p * 6.28318530718f);
            break;
        case 1:
            out_b = (p < 0.5f) ? (4.0f * p - 1.0f) : (3.0f - 4.0f * p);
            break;
        case 2:
            out_b = 2.0f * p - 1.0f - polyblep(p, dt);
            break;
        case 3: {
            float w = clampf(pw_next, 0.05f, 0.95f);
            float sq = (p < w) ? 1.0f : -1.0f;
            sq += polyblep(p, dt);
            float p2 = p - w;
            if (p2 < 0.0f) p2 += 1.0f;
            sq -= polyblep(p2, dt);
            out_b = sq;
            break;
        }
    }

    return out_a * (1.0f - wf_frac) + out_b * wf_frac;
}

/* ================================================================== */
/*  Wave morph table                                                   */
/* ================================================================== */

/* 9 milestone positions (including endpoints) with continuous interpolation */
typedef struct {
    float pos;          /* 0.0 – 1.0 position */
    float osc1_level;
    float osc2_level;
    int   osc1_wf;      /* 0=sine 1=tri 2=saw 3=square */
    int   osc2_wf;
    float osc1_pw;
    float osc2_pw;
    float fm_depth;     /* FM: osc2 modulates osc1 pitch (semitones) */
} morph_point_t;

static const morph_point_t g_morph[] = {
    { 0.00f, 1.0f, 0.0f, 2, 3, 0.5f, 0.5f, 0.30f },  /* FM: saw + square mod */
    { 0.14f, 0.0f, 1.0f, 2, 1, 0.5f, 0.5f, 0.00f },  /* OSC2 triangle */
    { 0.28f, 1.0f, 1.0f, 3, 1, 0.5f, 0.5f, 0.00f },  /* square + triangle */
    { 0.43f, 1.0f, 0.0f, 3, 1, 0.5f, 0.5f, 0.00f },  /* square only */
    { 0.57f, 1.0f, 1.0f, 3, 2, 0.5f, 0.5f, 0.00f },  /* square + saw */
    { 0.71f, 0.0f, 1.0f, 3, 2, 0.5f, 0.5f, 0.00f },  /* saw only */
    { 0.86f, 1.0f, 1.0f, 2, 2, 0.5f, 0.5f, 0.00f },  /* saw + saw */
    { 1.00f, 1.0f, 1.0f, 2, 2, 0.15f, 0.5f, 0.00f }, /* saw + saw + PWM */
};
#define MORPH_COUNT ((int)(sizeof(g_morph) / sizeof(g_morph[0])))

/* Interpolate all morph parameters from wave position (0–1) */
typedef struct {
    float osc1_level, osc2_level;
    int   osc1_wf, osc2_wf;
    int   osc1_wf_next, osc2_wf_next;
    float osc1_wf_frac, osc2_wf_frac;
    float osc1_pw, osc2_pw;
    float osc1_pw_next, osc2_pw_next;
    float fm_depth;
} morph_state_t;

static morph_state_t morph_interpolate(float wave) {
    wave = clampf(wave, 0.0f, 1.0f);
    morph_state_t m;
    memset(&m, 0, sizeof(m));

    /* Find surrounding milestones */
    int hi = 1;
    while (hi < MORPH_COUNT - 1 && g_morph[hi].pos < wave) hi++;
    int lo = hi - 1;

    const morph_point_t *a = &g_morph[lo];
    const morph_point_t *b = &g_morph[hi];
    float range = b->pos - a->pos;
    float t = (range > 0.001f) ? (wave - a->pos) / range : 0.0f;
    t = clampf(t, 0.0f, 1.0f);

    /* Interpolate levels */
    m.osc1_level = a->osc1_level + t * (b->osc1_level - a->osc1_level);
    m.osc2_level = a->osc2_level + t * (b->osc2_level - a->osc2_level);
    m.fm_depth   = a->fm_depth   + t * (b->fm_depth   - a->fm_depth);

    /* Waveform crossfading: if waveforms differ between milestones, crossfade */
    m.osc1_wf = a->osc1_wf;
    m.osc1_wf_next = b->osc1_wf;
    m.osc1_wf_frac = (a->osc1_wf != b->osc1_wf) ? t : 0.0f;

    m.osc2_wf = a->osc2_wf;
    m.osc2_wf_next = b->osc2_wf;
    m.osc2_wf_frac = (a->osc2_wf != b->osc2_wf) ? t : 0.0f;

    /* Interpolate pulse widths */
    m.osc1_pw = a->osc1_pw + t * (b->osc1_pw - a->osc1_pw);
    m.osc2_pw = a->osc2_pw + t * (b->osc2_pw - a->osc2_pw);
    m.osc1_pw_next = b->osc1_pw;
    m.osc2_pw_next = b->osc2_pw;

    return m;
}

/* ================================================================== */
/*  Interval quantization (Typhon-style)                               */
/* ================================================================== */

/* Quantize to semitones, except within ±0.5 of 0, +12, +24 where
   it's unquantized for subtle detuning. */
static float quantize_interval(float semitones) {
    float abs_s = fabsf(semitones);
    /* Check unquantized zones: near 0, 12, 24 */
    float near0  = fabsf(semitones);
    float near12 = fabsf(semitones - 12.0f);
    float near_12 = fabsf(semitones + 12.0f);
    float near24 = fabsf(semitones - 24.0f);
    float near_24 = fabsf(semitones + 24.0f);
    (void)abs_s;
    if (near0 < 0.5f || near12 < 0.5f || near_12 < 0.5f ||
        near24 < 0.5f || near_24 < 0.5f)
        return semitones;
    return roundf(semitones);
}

/* ================================================================== */
/*  Instance                                                           */
/* ================================================================== */

typedef struct {
    putty_osc_t osc1;
    putty_osc_t osc2;
    putty_filter_t filter;
    putty_env_t env;

    /* Parameters (user-facing integers, converted to float internally) */
    int p_wave;         /* 0–100 */
    int p_interval;     /* -24 to +24 */
    int p_cutoff;       /* 0–100 */
    int p_resonance;    /* 0–100 */
    int p_env_depth;    /* -100 to +100 */
    int p_attack;       /* 1–8000 ms */
    int p_decay;        /* 1–8000 ms */
    int p_sustain;      /* 0–100 */
    int p_release;      /* 1–8000 ms */

    /* Voice state */
    int   note;         /* current MIDI note, -1 if none */
    float note_freq;    /* Hz of current note */
    float velocity;     /* 0–1 */
    int   gate;
    float dc_block;     /* DC-blocking filter state */

    float sample_rate;
} putty_instance_t;

static const host_api_v1_t *g_host = NULL;

static void putty_log(const char *msg) {
    if (g_host && g_host->log) {
        char buf[256];
        snprintf(buf, sizeof(buf), "[putty] %s", msg);
        g_host->log(buf);
    }
}

/* ================================================================== */
/*  Plugin API v2 implementation                                       */
/* ================================================================== */

static void *v2_create_instance(const char *module_dir, const char *json_defaults) {
    (void)module_dir; (void)json_defaults;
    putty_instance_t *inst = calloc(1, sizeof(putty_instance_t));
    if (!inst) return NULL;

    inst->sample_rate = 44100.0f;
    osc_init(&inst->osc1, inst->sample_rate);
    osc_init(&inst->osc2, inst->sample_rate);
    filter_init(&inst->filter, inst->sample_rate);
    env_init(&inst->env, inst->sample_rate);

    /* Defaults */
    inst->p_wave      = 0;
    inst->p_interval  = 0;
    inst->p_cutoff    = 80;
    inst->p_resonance = 10;
    inst->p_env_depth = 30;
    inst->p_attack    = 5;
    inst->p_decay     = 200;
    inst->p_sustain   = 70;
    inst->p_release   = 300;
    inst->note        = -1;

    /* Sync envelope from defaults */
    env_set_adsr(&inst->env,
                 inst->p_attack  / 1000.0f,
                 inst->p_decay   / 1000.0f,
                 inst->p_sustain / 100.0f,
                 inst->p_release / 1000.0f);

    putty_log("create_instance");
    return inst;
}

static void v2_destroy_instance(void *instance) {
    free(instance);
}

static void v2_on_midi(void *instance, const uint8_t *msg, int len, int source) {
    (void)source;
    putty_instance_t *inst = (putty_instance_t *)instance;
    if (!inst || len < 1) return;

    uint8_t status = msg[0] & 0xF0;
    uint8_t d1 = (len > 1) ? msg[1] : 0;
    uint8_t d2 = (len > 2) ? msg[2] : 0;

    if (status == 0x90 && d2 > 0) {
        /* Note on */
        inst->note = d1;
        inst->note_freq = 440.0f * powf(2.0f, ((float)d1 - 69.0f) / 12.0f);
        inst->velocity = (float)d2 / 127.0f;
        inst->gate = 1;
        env_gate_on(&inst->env, inst->velocity);
        return;
    }
    if (status == 0x80 || (status == 0x90 && d2 == 0)) {
        /* Note off — only release if it's the current note (last-note priority) */
        if (d1 == inst->note) {
            inst->gate = 0;
            env_gate_off(&inst->env);
        }
        return;
    }
    if (status == 0xB0 && d1 == 123) {
        /* All notes off */
        inst->gate = 0;
        inst->note = -1;
        env_gate_off(&inst->env);
    }
}

static void v2_set_param(void *instance, const char *key, const char *val) {
    putty_instance_t *inst = (putty_instance_t *)instance;
    if (!inst || !key || !val) return;

    float fv = (float)atof(val);
    int iv = atoi(val);

    if      (!strcmp(key, "wave"))       inst->p_wave      = clamp_int(iv, 0, 100);
    else if (!strcmp(key, "interval"))   inst->p_interval  = clamp_int(iv, -24, 24);
    else if (!strcmp(key, "cutoff"))     inst->p_cutoff    = clamp_int(iv, 0, 100);
    else if (!strcmp(key, "resonance"))  inst->p_resonance = clamp_int(iv, 0, 100);
    else if (!strcmp(key, "env_depth"))  inst->p_env_depth = clamp_int(iv, -100, 100);
    else if (!strcmp(key, "attack"))     inst->p_attack    = clamp_int(iv, 1, 8000);
    else if (!strcmp(key, "decay"))      inst->p_decay     = clamp_int(iv, 1, 8000);
    else if (!strcmp(key, "sustain"))    inst->p_sustain   = clamp_int(iv, 0, 100);
    else if (!strcmp(key, "release"))    inst->p_release   = clamp_int(iv, 1, 8000);
    else if (!strcmp(key, "state")) {
        /* Restore from JSON — simple key:value parsing */
        float f;
        const char *p;
        const char *keys[] = {"wave","interval","cutoff","resonance","env_depth",
                              "attack","decay","sustain","release",NULL};
        for (int i = 0; keys[i]; i++) {
            char search[64];
            snprintf(search, sizeof(search), "\"%s\":", keys[i]);
            p = strstr(val, search);
            if (p) {
                p += strlen(search);
                while (*p == ' ') p++;
                f = (float)atof(p);
                char vbuf[32];
                snprintf(vbuf, sizeof(vbuf), "%d", (int)f);
                v2_set_param(instance, keys[i], vbuf);
            }
        }
        return;
    }
    (void)fv;

    /* Sync envelope from params */
    env_set_adsr(&inst->env,
                 inst->p_attack  / 1000.0f,
                 inst->p_decay   / 1000.0f,
                 inst->p_sustain / 100.0f,
                 inst->p_release / 1000.0f);
}

static int v2_get_param(void *instance, const char *key, char *buf, int buf_len) {
    putty_instance_t *inst = (putty_instance_t *)instance;
    if (!inst || !key || !buf || buf_len < 1) return -1;

    if      (!strcmp(key, "wave"))       return snprintf(buf, buf_len, "%d", inst->p_wave);
    else if (!strcmp(key, "interval"))   return snprintf(buf, buf_len, "%d", inst->p_interval);
    else if (!strcmp(key, "cutoff"))     return snprintf(buf, buf_len, "%d", inst->p_cutoff);
    else if (!strcmp(key, "resonance"))  return snprintf(buf, buf_len, "%d", inst->p_resonance);
    else if (!strcmp(key, "env_depth"))  return snprintf(buf, buf_len, "%d", inst->p_env_depth);
    else if (!strcmp(key, "attack"))     return snprintf(buf, buf_len, "%d", inst->p_attack);
    else if (!strcmp(key, "decay"))      return snprintf(buf, buf_len, "%d", inst->p_decay);
    else if (!strcmp(key, "sustain"))    return snprintf(buf, buf_len, "%d", inst->p_sustain);
    else if (!strcmp(key, "release"))    return snprintf(buf, buf_len, "%d", inst->p_release);
    else if (!strcmp(key, "state")) {
        return snprintf(buf, buf_len,
            "{\"wave\":%d,\"interval\":%d,\"cutoff\":%d,\"resonance\":%d,"
            "\"env_depth\":%d,\"attack\":%d,\"decay\":%d,\"sustain\":%d,\"release\":%d}",
            inst->p_wave, inst->p_interval, inst->p_cutoff, inst->p_resonance,
            inst->p_env_depth, inst->p_attack, inst->p_decay, inst->p_sustain,
            inst->p_release);
    }
    else if (!strcmp(key, "chain_params")) {
        const char *p =
            "["
            "{\"key\":\"wave\",\"name\":\"Wave\",\"type\":\"int\",\"min\":0,\"max\":100,\"step\":1},"
            "{\"key\":\"interval\",\"name\":\"Interval\",\"type\":\"int\",\"min\":-24,\"max\":24,\"step\":1},"
            "{\"key\":\"cutoff\",\"name\":\"Cutoff\",\"type\":\"int\",\"min\":0,\"max\":100,\"step\":1},"
            "{\"key\":\"resonance\",\"name\":\"Res\",\"type\":\"int\",\"min\":0,\"max\":100,\"step\":1},"
            "{\"key\":\"env_depth\",\"name\":\"Env Depth\",\"type\":\"int\",\"min\":-100,\"max\":100,\"step\":1},"
            "{\"key\":\"attack\",\"name\":\"Attack\",\"type\":\"int\",\"min\":1,\"max\":8000,\"step\":1},"
            "{\"key\":\"decay\",\"name\":\"Decay\",\"type\":\"int\",\"min\":1,\"max\":8000,\"step\":1},"
            "{\"key\":\"sustain\",\"name\":\"Sustain\",\"type\":\"int\",\"min\":0,\"max\":100,\"step\":1},"
            "{\"key\":\"release\",\"name\":\"Release\",\"type\":\"int\",\"min\":1,\"max\":8000,\"step\":1}"
            "]";
        return snprintf(buf, buf_len, "%s", p);
    }

    return -1;
}

static int v2_get_error(void *instance, char *buf, int buf_len) {
    (void)instance;
    if (buf && buf_len > 0) buf[0] = '\0';
    return 0;
}

/* ================================================================== */
/*  Render block                                                       */
/* ================================================================== */

static void v2_render_block(void *instance, int16_t *out_lr, int frames) {
    putty_instance_t *inst = (putty_instance_t *)instance;
    if (!inst || !out_lr || frames <= 0) return;

    /* Convert params to working values */
    float wave_norm    = inst->p_wave / 100.0f;
    float interval_st  = quantize_interval((float)inst->p_interval);
    float cutoff_norm  = inst->p_cutoff / 100.0f;
    float resonance    = inst->p_resonance / 100.0f * 1.1f; /* scale to 0–1.1 range */
    float env_depth    = inst->p_env_depth / 100.0f;

    /* Exponential cutoff mapping: 20 Hz to 20000 Hz */
    float base_cutoff_hz = 20.0f * powf(1000.0f, cutoff_norm);
    float max_sweep_hz = 18000.0f;

    /* OSC2 frequency ratio from interval */
    float osc2_ratio = powf(2.0f, interval_st / 12.0f);

    /* Get morph state */
    morph_state_t m = morph_interpolate(wave_norm);

    for (int i = 0; i < frames; i++) {
        float env_val = env_process(&inst->env);
        if (inst->note < 0 && env_val < 0.0001f) {
            out_lr[i * 2] = 0;
            out_lr[i * 2 + 1] = 0;
            continue;
        }

        float freq1 = inst->note_freq;
        float freq2 = inst->note_freq * osc2_ratio;

        /* FM modulation: osc2 modulates osc1 pitch */
        float fm_mod = 0.0f;
        if (m.fm_depth > 0.001f) {
            /* Read osc2 output for FM (use simple sine for modulator) */
            float mod_signal = sinf(inst->osc2.phase * 6.28318530718f);
            fm_mod = mod_signal * m.fm_depth;
            freq1 *= powf(2.0f, fm_mod / 12.0f);
        }

        /* Render oscillators */
        float s1 = osc_render(&inst->osc1, freq1, m.osc1_wf,
                              m.osc1_pw, m.osc1_wf_frac,
                              m.osc1_wf_next, m.osc1_pw_next);
        float s2 = osc_render(&inst->osc2, freq2, m.osc2_wf,
                              m.osc2_pw, m.osc2_wf_frac,
                              m.osc2_wf_next, m.osc2_pw_next);

        /* Mix oscillators */
        float mix = s1 * m.osc1_level + s2 * m.osc2_level;
        /* Normalize to avoid clipping when both are full */
        float total_level = m.osc1_level + m.osc2_level;
        if (total_level > 1.0f) mix /= total_level;

        /* Filter */
        float cutoff_hz = base_cutoff_hz + env_val * env_depth * max_sweep_hz;
        cutoff_hz = clampf(cutoff_hz, 20.0f, 18000.0f);
        filter_set_freq(&inst->filter, cutoff_hz);
        float filtered = filter_process(&inst->filter, mix, resonance);

        /* DC blocking */
        inst->dc_block += (filtered - inst->dc_block) * 0.00005f;
        filtered -= inst->dc_block;

        /* VCA: envelope controls amplitude */
        float amp = filtered * env_val * 0.85f;
        amp = clampf(amp, -1.0f, 1.0f);

        int16_t s = (int16_t)(amp * 32767.0f);
        out_lr[i * 2] = s;
        out_lr[i * 2 + 1] = s;
    }
}

/* ================================================================== */
/*  API table & init                                                   */
/* ================================================================== */

static plugin_api_v2_t g_api = {
    .api_version     = MOVE_PLUGIN_API_VERSION_2,
    .create_instance = v2_create_instance,
    .destroy_instance = v2_destroy_instance,
    .on_midi         = v2_on_midi,
    .set_param       = v2_set_param,
    .get_param       = v2_get_param,
    .get_error       = v2_get_error,
    .render_block    = v2_render_block
};

plugin_api_v2_t *move_plugin_init_v2(const host_api_v1_t *host) {
    g_host = host;
    putty_log("init v2");
    return &g_api;
}
