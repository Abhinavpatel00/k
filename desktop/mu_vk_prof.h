/*
 * mu_vk_prof.h -- optional profiler & memory budget tracker for desktop mu_vk.
 *
 * Compile-time gated by MU_VK_PROFILE (default: 1 in debug, 0 when NDEBUG).
 * When MU_VK_PROFILE == 0, every macro and inline helper compiles to nothing
 * (0 bytes in Ctx, 0 CPU instructions, 0 VkQueryPool).
 *
 * Reuses external/mu_lib:
 *   - mu_stats.h       (Welford online stats + p50/p90/p99 log histogram)
 *   - mu_profile.h     (wait-free CPU scope timers + Chrome trace ring)
 *   - mu_alloc_stats.h (opt-in CPU heap accounting; no global malloc hook)
 *   - VMA vmaGetHeapBudgets() (opportunistic VK_EXT_memory_budget)
 */
#ifndef MU_VK_PROF_H
#define MU_VK_PROF_H

#include "mu_vk.h"

#if MU_VK_PROFILE
#include "mu/mu_alloc_stats.h"
#include "mu/mu_profile.h"
#include "mu/mu_stats.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#ifndef MU_VK_PROF_MAX_GPU_SPANS
#define MU_VK_PROF_MAX_GPU_SPANS 32u /* 2 timestamps per span -> 64 queries/slot */
#endif
#ifndef MU_VK_PROF_SPAN_NAME_LEN
#define MU_VK_PROF_SPAN_NAME_LEN 32u
#endif
#ifndef MU_VK_PROF_DEFAULT_WARN_PCT
#define MU_VK_PROF_DEFAULT_WARN_PCT 75u
#endif
#ifndef MU_VK_PROF_DEFAULT_CRIT_PCT
#define MU_VK_PROF_DEFAULT_CRIT_PCT 90u
#endif

typedef enum MemCat {
    MEM_CAT_BUFFERS = 0,
    MEM_CAT_TEXTURES,
    MEM_CAT_RENDER_TARGETS,
    MEM_CAT_RINGS,
    MEM_CAT_COUNT
} MemCat;

typedef enum MemPressure {
    MEM_OK = 0,
    MEM_WARN,
    MEM_CRIT
} MemPressure;

typedef struct FrameCounters {
    uint32_t draws;
    uint32_t indexed_draws;
    uint32_t indirect_draws;
    uint32_t dispatches;
    uint32_t tris;
    uint32_t pipe_binds;
    uint32_t pipe_skips;
    uint32_t set_binds;
    uint32_t push_bytes;
    uint32_t pass_begins;
    uint32_t barriers;
    uint64_t upload_bytes;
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
    char     name[MU_VK_PROF_SPAN_NAME_LEN];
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
    GpuSpan       gpu_spans[MU_VK_PROF_MAX_GPU_SPANS];
    FrameCounters counters;
    RingStats     ubo_ring;
    RingStats     vbo_ring;
    RingStats     staging_ring;
    MemSnapshot   mem;
} ProfSnapshot;

#if MU_VK_PROFILE

#define VK_CPU_SCOPE(name_str) MU_TRACE_SCOPE(name_str)

uint32_t prof_gpu_begin(Cmd *cmd, const char *name); /* returns span id or UINT32_MAX */
void     prof_gpu_end(Cmd *cmd, uint32_t span_id);
void     prof_snapshot(const Ctx *c, ProfSnapshot *out);
void     prof_reset_stats(Ctx *c);
bool     prof_log_summary(Ctx *c, double interval_sec);
bool     prof_export_chrome_trace(const Ctx *c, const char *path);

/* Opt-in CPU heap accounting (mu_alloc_stats, no global malloc interposing). */
void    *prof_cpu_alloc(Ctx *c, size_t bytes);
void    *prof_cpu_realloc(Ctx *c, void *ptr, size_t bytes);
void     prof_cpu_free(Ctx *c, void *ptr);

#else /* MU_VK_PROFILE == 0: zero-overhead stubs */

#define VK_CPU_SCOPE(name_str) if (1)

MU_FORCE_INLINE uint32_t prof_gpu_begin(Cmd *cmd, const char *name)
    { (void)cmd; (void)name; return UINT32_MAX; }
MU_FORCE_INLINE void     prof_gpu_end(Cmd *cmd, uint32_t span_id)
    { (void)cmd; (void)span_id; }
MU_FORCE_INLINE void     prof_snapshot(const Ctx *c, ProfSnapshot *out)
    { (void)c; if (out) MU_MEMSET(out, 0, sizeof(*out)); }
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

#endif /* MU_VK_PROFILE */

#ifdef __cplusplus
}
#endif

#endif /* MU_VK_PROF_H */
