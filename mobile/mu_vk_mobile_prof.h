/*
 * mu_vk_mobile_prof.h -- optional profiler, memory budget tracker & overlay.
 *
 * Compile-time gated by MU_VKM_PROFILE (default: 1 in debug, 0 when NDEBUG).
 * When MU_VKM_PROFILE == 0, every macro and inline helper compiles to nothing
 * (0 bytes in Ctx, 0 CPU instructions, 0 VkQueryPool).
 *
 * Reuses external/mu_lib:
 *   - mu_stats.h       (Welford online stats + p50/p90/p99 log histogram)
 *   - mu_profile.h     (wait-free CPU scope timers + trace ring)
 *   - mu_alloc_stats.h (opt-in CPU heap accounting; no global malloc hook)
 *   - VMA vmaGetHeapBudgets() (opportunistic VK_EXT_memory_budget)
 *   - Android AThermalManager (minSdk 30 native NDK thermal status/headroom)
 */
#ifndef MU_VK_MOBILE_PROF_H
#define MU_VK_MOBILE_PROF_H

#include "mu_vk_mobile.h"

#if MU_VKM_PROFILE
#include "mu/mu_alloc_stats.h"
#include "mu/mu_profile.h"
#include "mu/mu_stats.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#ifndef MU_VKM_PROF_MAX_GPU_SPANS
#define MU_VKM_PROF_MAX_GPU_SPANS 32u /* 2 timestamps per span -> 64 queries/slot */
#endif
#ifndef MU_VKM_PROF_SPAN_NAME_LEN
#define MU_VKM_PROF_SPAN_NAME_LEN 32u
#endif
#ifndef MU_VKM_PROF_DEFAULT_WARN_PCT
#define MU_VKM_PROF_DEFAULT_WARN_PCT 75u
#endif
#ifndef MU_VKM_PROF_DEFAULT_CRIT_PCT
#define MU_VKM_PROF_DEFAULT_CRIT_PCT 90u
#endif

typedef enum MemCat {
    MEM_CAT_BUFFERS = 0,
    MEM_CAT_TEXTURES,
    MEM_CAT_RENDER_TARGETS,
    MEM_CAT_TRANSIENT_LAZY,
    MEM_CAT_RINGS,
    MEM_CAT_COUNT
} MemCat;

typedef enum MemPressure {
    MEM_OK = 0,
    MEM_WARN,
    MEM_CRIT
} MemPressure;

typedef enum ThermalStatus {
    THERMAL_NONE = 0,
    THERMAL_LIGHT,
    THERMAL_MODERATE,
    THERMAL_SEVERE,
    THERMAL_CRITICAL,
    THERMAL_EMERGENCY,
    THERMAL_SHUTDOWN,
    THERMAL_UNKNOWN
} ThermalStatus;

typedef struct FrameCounters {
    uint32_t draws;
    uint32_t indexed_draws;
    uint32_t tris;
    uint32_t pipe_binds;
    uint32_t pipe_skips;
    uint32_t set_binds;
    uint32_t push_bytes;
    uint32_t pass_begins;
    uint32_t subpasses;
    uint32_t barriers;
    uint64_t upload_bytes;
    uint32_t transient_sets_used;
    uint32_t deferred_pending;
    uint32_t deferred_reaped;
} FrameCounters;

typedef struct RingStats {
    uint64_t used;
    uint64_t peak;
    uint64_t cap;
} RingStats;

typedef struct TimingPct {
    double last_ms;
    double mean_ms;
    double min_ms;
    double max_ms;
    double p50_ms;
    double p90_ms;
    double p99_ms;
} TimingPct;

typedef struct GpuSpan {
    char     name[MU_VKM_PROF_SPAN_NAME_LEN];
    double   dur_ms;
    uint64_t start_ticks;
    uint64_t end_ticks;
} GpuSpan;

typedef struct MemSnapshot {
    uint64_t    cat_bytes[MEM_CAT_COUNT];
    uint64_t    total_live_bytes;
    uint64_t    heap_usage_bytes;
    uint64_t    heap_budget_bytes;
    uint64_t    cap_bytes;          /* optional hard cap from CtxDesc */
    bool        has_ext_budget;     /* true when VK_EXT_memory_budget active */
    MemPressure pressure;
    uint32_t    warn_pct;
    uint32_t    crit_pct;
    uint64_t    cpu_current_bytes;
    uint64_t    cpu_peak_bytes;
    uint64_t    cpu_alloc_count;
} MemSnapshot;

typedef struct ProfSnapshot {
    uint64_t      frame;
    TimingPct     cpu_frame;
    TimingPct     cpu_wait;
    TimingPct     cpu_submit;
    double        gpu_frame_ms;
    bool          gpu_timestamps_valid;
    uint32_t      gpu_span_count;
    GpuSpan       gpu_spans[MU_VKM_PROF_MAX_GPU_SPANS];
    FrameCounters counters;
    RingStats     ubo_ring;
    RingStats     vbo_ring;
    RingStats     staging_ring;
    RingStats     cpu_arena;
    MemSnapshot   mem;
    ThermalStatus thermal_status;
    float         thermal_headroom;   /* < 0.0f if unavailable */
} ProfSnapshot;

#if MU_VKM_PROFILE

#define VKM_CPU_SCOPE(name_str) MU_TRACE_SCOPE(name_str)

uint32_t    prof_gpu_begin(Cmd *cmd, const char *name); /* returns span id or UINT32_MAX */
void        prof_gpu_end(Cmd *cmd, uint32_t span_id);
void        prof_snapshot(const Ctx *c, ProfSnapshot *out);
void        prof_reset_stats(Ctx *c);
bool        prof_log_summary(Ctx *c, double interval_sec);
bool        prof_export_chrome_trace(const Ctx *c, const char *path);

/* Opt-in CPU heap accounting (mu_alloc_stats, no global malloc interposing). */
void       *prof_cpu_alloc(Ctx *c, size_t bytes);
void       *prof_cpu_realloc(Ctx *c, void *ptr, size_t bytes);
void        prof_cpu_free(Ctx *c, void *ptr);

/* Forward decl for optional Batch2D overlay helper */
struct Batch2D;

#else /* MU_VKM_PROFILE == 0: zero-overhead stubs */

#define VKM_CPU_SCOPE(name_str) if (1)

MU_FORCE_INLINE uint32_t prof_gpu_begin(Cmd *cmd, const char *name)
    { (void)cmd; (void)name; return UINT32_MAX; }
MU_FORCE_INLINE void     prof_gpu_end(Cmd *cmd, uint32_t span_id)
    { (void)cmd; (void)span_id; }
MU_FORCE_INLINE void     prof_snapshot(const Ctx *c, ProfSnapshot *out)
    { (void)c; if (out) { MU_MEMSET(out, 0, sizeof(*out)); out->thermal_headroom = -1.0f; } }
MU_FORCE_INLINE void     prof_reset_stats(Ctx *c) { (void)c; }
MU_FORCE_INLINE bool     prof_log_summary(Ctx *c, double interval_sec)
    { (void)c; (void)interval_sec; return false; }
MU_FORCE_INLINE bool     prof_export_chrome_trace(const Ctx *c, const char *path)
    { (void)c; (void)path; return false; }
MU_FORCE_INLINE void    *prof_cpu_alloc(Ctx *c, size_t bytes)
    { (void)c; return MU_MALLOC(bytes); }
MU_FORCE_INLINE void    *prof_cpu_realloc(Ctx *c, void *ptr, size_t bytes)
    { (void)c; return MU_REALLOC(ptr, bytes); }
MU_FORCE_INLINE void     prof_cpu_free(Ctx *c, void *ptr)
    { (void)c; MU_FREE(ptr); }

#endif /* MU_VKM_PROFILE */

/* ----------------------------------------------------------------------- */
/* Minimal zero-texture Batch2D overlay (bars + built-in 5x7 bitmap font)  */
/* ----------------------------------------------------------------------- */

#if MU_VKM_PROFILE && defined(MU_VK_MOBILE_2D_H)

/* Compact 5x7 glyph rows for uppercase ASCII / digits / punctuation used in HUD */
MU_INLINE const uint8_t *vkm__glyph5x7(char ch)
{
    static const uint8_t kSpace[7] = {0,0,0,0,0,0,0};
    static const uint8_t kDigits[10][7] = {
        {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, /* 0 */
        {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, /* 1 */
        {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}, /* 2 */
        {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}, /* 3 */
        {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, /* 4 */
        {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, /* 5 */
        {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, /* 6 */
        {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, /* 7 */
        {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, /* 8 */
        {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}, /* 9 */
    };
    static const uint8_t kAlpha[26][7] = {
        {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, /* A */
        {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, /* B */
        {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, /* C */
        {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}, /* D */
        {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, /* E */
        {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, /* F */
        {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, /* G */
        {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, /* H */
        {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, /* I */
        {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}, /* J */
        {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, /* K */
        {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, /* L */
        {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, /* M */
        {0x11,0x11,0x19,0x15,0x13,0x11,0x11}, /* N */
        {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, /* O */
        {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, /* P */
        {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, /* Q */
        {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, /* R */
        {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, /* S */
        {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, /* T */
        {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, /* U */
        {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, /* V */
        {0x11,0x11,0x11,0x15,0x15,0x1B,0x11}, /* W */
        {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, /* X */
        {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}, /* Y */
        {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}, /* Z */
    };
    static const uint8_t kDot[7]   = {0,0,0,0,0,0x0C,0x0C};
    static const uint8_t kColon[7] = {0,0x0C,0x0C,0,0x0C,0x0C,0};
    static const uint8_t kSlash[7] = {0x01,0x02,0x02,0x04,0x08,0x08,0x10};
    static const uint8_t kEq[7]    = {0,0,0x1F,0,0x1F,0,0};
    static const uint8_t kPct[7]   = {0x19,0x19,0x02,0x04,0x08,0x13,0x13};
    static const uint8_t kDash[7]  = {0,0,0,0x1F,0,0,0};

    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
    if (ch >= '0' && ch <= '9') return kDigits[ch - '0'];
    if (ch >= 'A' && ch <= 'Z') return kAlpha[ch - 'A'];
    if (ch == '.') return kDot;
    if (ch == ':') return kColon;
    if (ch == '/') return kSlash;
    if (ch == '=') return kEq;
    if (ch == '%') return kPct;
    if (ch == '-') return kDash;
    return kSpace;
}

MU_INLINE void vkm__draw_text5x7(Batch2D *b, float x, float y, float px,
                                 const char *text, uint32_t rgba)
{
    for (size_t i = 0; text[i]; ++i) {
        const uint8_t *g = vkm__glyph5x7(text[i]);
        for (int r = 0; r < 7; ++r) {
            uint8_t row = g[r];
            for (int col = 0; col < 5; ++col) {
                if (row & (1u << (4 - col)))
                    batch2d_rect(b, x + (float)col * px, y + (float)r * px, px, px, rgba);
            }
        }
        x += 6.0f * px;
    }
}

MU_INLINE void prof_overlay_draw(const Ctx *c, Batch2D *batch, float x, float y, float scale)
{
    if (!c || !batch) return;
    ProfSnapshot s;
    prof_snapshot(c, &s);

    float px = (scale > 0.0f) ? scale : 2.0f;
    float w = 230.0f * px;
    float h = 58.0f * px;
    /* Panel backdrop */
    batch2d_rect(batch, x, y, w, h, 0xCC0D1117u);

    uint32_t mem_col = (s.mem.pressure == MEM_CRIT) ? 0xFF4444FFu :
                       (s.mem.pressure == MEM_WARN) ? 0xFF33BBFFu : 0xFF55DD66u;
    uint32_t txt_col = 0xFFF2F5F8u;

    /* Text lines */
    char line1[64], line2[64], line3[64];
    double fps = (s.cpu_frame.mean_ms > 0.01) ? (1000.0 / s.cpu_frame.mean_ms) : 0.0;
    snprintf(line1, sizeof(line1), "FPS:%.0f P50:%.1f P99:%.1f", fps, s.cpu_frame.p50_ms, s.cpu_frame.p99_ms);
    snprintf(line2, sizeof(line2), "GPU:%.2f DRW:%u/%u", s.gpu_frame_ms, s.counters.draws, s.counters.pipe_skips);
    double live_mb = (double)s.mem.total_live_bytes / (1024.0 * 1024.0);
    double lazy_mb = (double)s.mem.cat_bytes[MEM_CAT_TRANSIENT_LAZY] / (1024.0 * 1024.0);
    double bud_mb  = (double)(s.mem.cap_bytes ? s.mem.cap_bytes : s.mem.heap_budget_bytes) / (1024.0 * 1024.0);
    snprintf(line3, sizeof(line3), "MEM:%.1f/%.0f LAZY:%.1f TH:%d", live_mb, bud_mb, lazy_mb, (int)s.thermal_status);

    vkm__draw_text5x7(batch, x + 6.0f * px, y + 6.0f * px,  px, line1, txt_col);
    vkm__draw_text5x7(batch, x + 6.0f * px, y + 18.0f * px, px, line2, txt_col);
    vkm__draw_text5x7(batch, x + 6.0f * px, y + 30.0f * px, px, line3, mem_col);

    /* Frame budget bar (16.67ms target) */
    float bar_w = w - 12.0f * px;
    float bar_h = 5.0f * px;
    float f_frac = (float)(s.cpu_frame.last_ms / 16.67);
    if (f_frac > 1.0f) f_frac = 1.0f;
    batch2d_rect(batch, x + 6.0f * px, y + 42.0f * px, bar_w, bar_h, 0xFF283040u);
    batch2d_rect(batch, x + 6.0f * px, y + 42.0f * px, bar_w * f_frac, bar_h,
                 (s.cpu_frame.last_ms > 16.67) ? 0xFF4466FFu : 0xFFEEEE44u);

    /* Memory budget bar */
    float m_denom = (bud_mb > 0.1) ? (float)bud_mb : 256.0f;
    float m_frac = (float)(live_mb / m_denom);
    if (m_frac > 1.0f) m_frac = 1.0f;
    batch2d_rect(batch, x + 6.0f * px, y + 49.0f * px, bar_w, bar_h, 0xFF283040u);
    batch2d_rect(batch, x + 6.0f * px, y + 49.0f * px, bar_w * m_frac, bar_h, mem_col);
}

#elif defined(MU_VK_MOBILE_2D_H)
MU_FORCE_INLINE void prof_overlay_draw(const Ctx *c, Batch2D *batch, float x, float y, float scale)
    { (void)c; (void)batch; (void)x; (void)y; (void)scale; }
#endif /* MU_VKM_PROFILE && MU_VK_MOBILE_2D_H */

#ifdef __cplusplus
}
#endif

#endif /* MU_VK_MOBILE_PROF_H */
