# mu_vk — design of a thin Vulkan 1.3 layer over `mu`

Status: **design pass 4 (2026-12-23)**. Documents + header design are the current
gate; **no implementation yet** until the header design is accepted. Every
decision from the design Q&A is recorded in §1 and §15, with rejected
alternatives and why in §15b.
- `DESIGN.md` — this file: layer architecture/decisions (updated to pass 4).
- `mu_vk/HEADER_DESIGN.md` — authoritative public API / single-header design.
- `mu_vk/docs/deferred-destroy-options.html` — deferred-destroy options + ASCII diagrams.
- `mu_vk/docs/skill-audit.html` — external Vulkan expert skill audit.
- `mu_vk/docs/bindless-vs-bindful.html` — descriptor update performance, bindless vs future mobile bindful.
Every `mu_*` signature in here was read out of this repo this session, not recalled.
Every claim about this sandbox is marked **[verified]** or **[unchecked]**.

---

## 0. The stated problem, and what this layer is for

You named the two enemies of Vulkan explicitly:

> "The main problem with vulkan is setup code and resource management."

So the layer is **not** a scene renderer, not an ECS-to-GPU bridge, not a material
system. It is a **Vulkan layer whose job is to delete those two problems** while
adding no per-draw cost:

| Enemy | Layer's answer | §|
|---|---|---|
| Setup code | Feature/extension requests are **bitfields, not `pNext` chains**; pipelines are **one POD recipe with zero-init defaults**; dynamic rendering deletes `VkRenderPass`/`VkFramebuffer` entirely | 4.1–4.3 |
| Resource management | Every GPU object is a **generational handle in a typed registry**; nothing is destroyed before its submission completes (**timeline-keyed `mu_deferred_free` queue**); transient memory is a **bump arena, never `vkAllocateMemory`**; debug builds ensure the registry is empty at shutdown | 5.1–5.3 |

**Non-negotiable:** frame-time path does zero allocation, zero hash lookups, zero
`malloc`, and no hidden barrier. "No overhead" is defined as a measurable budget in
§11, not as an adjective.

### Non-goals
- No automatic resource-state tracking: layouts are declared, not guessed (resolved, §4.2).
- No render graph / pass dependency solver in v1. Passes are an explicit array.
- No scene, camera, lighting, or material semantics. `mu/shaders/*.slang` already
  covers shading math; this layer stays below it.
- No C++. The repo is C99-clean and `perf_test/check_headers.sh` compiles every
  header as C99, C11 **and C++14** — these headers must survive the same gate.

---

## 1. Decisions already taken (nothing implicit)

| # | Decision | Chosen | Consequence |
|---|---|---|---|
| 1 | Contract | Follow `AGENTS.md` + use `mu` | compliance matrix §10 |
| 2 | Deliverable staging | **Docs + header design until accepted, then implementation** | milestones §14 |
| 3 | Scope | Thin Vulkan layer + minimal GLFW triangle demo, no overhead | §0, §14 |
| 4 | Baseline | **Vulkan 1.3 floor** | sync2 + dynamic rendering + descriptor indexing are **core**, no extension needed for the hot path |
| 5 | Code home | **`mu_vk/`** at repo root, outside `mu_lib` | `mu/` gains no Vulkan dependency; §2 is single-header sections |
| 6 | Memory | **vendor VMA (MPL-2.0)** | `vk_mem_alloc.h` only in the single implementation block (C++ TU) |
| 7 | Bindings | **bindless, N root sets; per-slot dirty bitsets flushed only for current slot after its wait** (§6) | one set layout, one root pipeline layout (graphics/compute share it; push-constant range `VK_SHADER_STAGE_ALL`) and 3 sets; slot IDs from `mu_id_pool`; one batched update call per dirty slot; no `UPDATE_AFTER_BIND` |
| 8 | Threading | **single-threaded record first** | arenas sized per-lane so lanes can be added later without touching call sites |
| 9 | Shaders | **SPIR-V agnostic; own minimal `mu_vk/shaders` only** | `external/mu_lib/mu/shaders` is ignored; §13 |
| 10 | Presentation | **swapchain-first** | see §8 for the constraint this creates, and the mitigation |
| 11 | Barriers | **explicit compact Stage/Access barrier arrays + layer layout mirror** | no hidden GPU work; no app layout tracking; §4.2 |
| 12 | Window ownership | **`ctx_desc.create_surface` callback returns caller-owned `VkSurfaceKHR`; no public surface handle/platform code in layer** | callback runs after instance before present-queue selection; §8 |
| 13 | Depth + Y flip | **reverse-Z, `GREATER` compare, negative `VkViewport.height`** | free flip, one owner (D4/D8) |
| 14 | Present | **BGRA8_SRGB, mailbox with FIFO fallback, frames-in-flight = 3** | retire tracked by timeline key (D34) (D6/D11) |
| 15 | Build/API surface | **single-header `mu_vk.h` + one `mu_vk_impl.cpp` (C++ impl), Makefile primary, CMake later** | `mu.h` never pulls Vulkan; header design in `mu_vk/HEADER_DESIGN.md` |
| 16 | Shader library | **ignore `mu/shaders`; compile own minimal shaders in `mu_vk/shaders` with slangc** | `mu_gate.slang`/`SHADER_FIXES.md` are absent here (§13) |
| 17 | Loader | **vendor volk (Vulkan-Headers v1.4.309 + volk + VMA in `mu_vk/third_party/`); runtime dlopen, no `-lvulkan` link** | D18 |
| 18 | Public object | **one fully transparent stack-allocated `ctx` (`ctx_init`/`ctx_shutdown`); no public `device`, no accessors** | D19; `mu_vk/HEADER_DESIGN.md` §5 |
| 19 | App-facing types | **layer-owned enums (`Aspect`, `Format`, `ImageLayout`, ...); `Vk*` only in public `ctx` handles + caller `VkSurfaceKHR`** | D20; zero Vk names gate |
| 20 | Pipeline caching (D3) | **none; app holds handles; debug asserts create outside frame** | §4.3 |
| 21 | Ring overrun (D5) | **debug `MU_PANIC`; release return `false` and caller drops/degrades frame** | §5.1 |
| 22 | Transient rings (D9) | **one per buffer usage: uniform / vertex / staging** | §5.1 |
| 23 | Bindings mirror (D10) | **scoped: constants + push-constant offsets/size + descriptor bindings/array sizes + static asserts; vertex/G-buffer layouts only for explicit layouts CPU writes; applies to `mu_vk/shaders`** | §6b |
| 24 | Reflection source (D16) | **compiled SPIR-V** | §6b |
| 25 | Specialization constants (D17) | **deleted from `pipeline_desc`; keep `bindings.h` mirror absolute** | §4.3 |
| 26 | Samplers (D15) | **decoupled image array + 16 sampler slots; benchmark `fs_pbr` later on RX 9070 XT** | §6 |
| 27 | Ring sizing | **compile-time defaults overridable in `ctx_desc`: uniform 256 KiB, vertex 12 MiB, staging 24 MiB totals** | §5.1; header design §2 |
| 28 | Bindless capacity | **overridable in `ctx_desc`; defaults 4096 images / 4096 buffers / 16 samplers** | §6 |
| 29 | Validation | **debug: enable if `VK_LAYER_KHRONOS_validation` present, else log and continue** | §9 |
| 30 | Demo | **`demo_triangle` uses vendored GLFW source; compile-verified here, runs where a display exists** | §14 |
| 31 | Tests | **plain C tests + `tools/png.c` stored-deflate PNG** | §12 |
| 32 | Logging | **`mu_log.h` logger, layer prefix; verbose off by default** | §9 |
| 33 | Git | **commit per milestone** | §14 |
| 34 | Deferred destruction | **timeline-keyed `mu_deferred_free`** (one keyed ring, breaking keyed redesign in `mu_lib` + `push_after` helper), **preallocated retire-record pool + token**, grow at `frame_begin` | §5.2; header §5.2 |
| 35 | `ctx` layout | **nested snake_case state structs**, strict 64B-aligned hot/cold layout with static asserts, embedded primary swapchain + target handle | header §5.1 |
| 36 | Feature chain | **stored `feature_chain`** (core, v11, v12, v13, maintenance5, eds2); 5 required defaults; maintenance5/EDS2/BDA/full_draw_index32 opt-in; no pipeline cache or imageless FB | §4.1; header §3.3 |
| 37 | Swapchain/delete defaults | **max 8 swapchain images; 1024 delete queue entries / 1024 retire records** (compile-time + `ctx_desc`) | header §2, §5 |
| 38 | Descriptor update | **per-frame-slot dirty bitsets; update only free slot's set after wait; one batched `vkUpdateDescriptorSets` per flush; optional `bindless_flush` before first `pass_begin`; no `UPDATE_AFTER_BIND`** | §6, header §6.4; §15b |
| 39 | Surface/init | **`ctx_desc.create_surface` callback after instance; selects present queue then device; no surface handle; null = headless** | §8, header §5 |
| 40 | Swapchain lifecycle | **optional maintenance1 present fences else deviceWaitIdle; `oldSwapchain` replacement; zero extent suspends target (`NOT_READY`)** | §8, header §6.3 |
| 41 | Barriers | **compact `barrier_desc` arrays; layer-owned Stage/Access flags; layer tracks image current layout** | §4.2, header §6.2 |
| 42 | Upload | **`image_upload` region descriptor; copy into staging ring now; record current/next frame; pending-upload capacity** | §5.4, header §6.1 |
| 43 | Uniforms/geometry | **dynamic UBO offset + vertex/index ring binds in `cmd_draw`; count all state changes (≤4/draw + pipeline bind)** | §6, header §6.7 |
| 44 | Errors/frame | **status set incl. NOT_READY/TIMEOUT/SURFACE_LOST/DEVICE_LOST/BAD_*; device lost poisons ctx; `frame_abort` signals timeline/presents; per-slot timeline wait; token indexes** | §5.2, §9, header §6.7 |
| 45 | Future bindful | **desktop stays bindless; future mobile bindful backend reuses core concepts, not root-layout API** | §15b, `bindless-vs-bindful.html` |

Vulkan 1.3 core content this design leans on (so the reader can check the plan is
even possible on a 1.3 device): `VK_KHR_synchronization2`, `VK_KHR_dynamic_rendering`,
`VK_KHR_maintenance4/5`, timeline semaphores and `VK_EXT_descriptor_indexing` (both
1.2 core), `VK_KHR_buffer_device_address` (1.2 core), `VK_KHR_swapchain` (an
instance/device extension we do enable explicitly). Deferred: descriptor buffering
and `VK_EXT_shader_object` are 1.4-era and deliberately **not** used.

---

## 2. Packaging, dependencies, and build — one header, vendored deps

**The layer lives in `mu_vk/` at the repo root, outside `mu_lib`.** `mu/` stays
renderer-agnostic, `mu.h` never pulls Vulkan, and the repo's own
`check_headers.sh` gate keeps working without a Vulkan SDK. The public API is a
**single header** `mu_vk/mu_vk.h` with an implementation block emitted only when
`MU_VK_IMPLEMENTATION` is defined. The one implementation TU is
`mu_vk/mu_vk_impl.cpp` (C++11 or later because VMA is C++; it exposes the API
`extern "C"`). The declaration section is C99/C11/C++14 clean. Full header
design is in `mu_vk/HEADER_DESIGN.md`; it is authoritative where it differs
from pass 1.

Sections inside `mu_vk.h` (logical modules, not separate files):

| Section | Responsibility |
|---|---|
| `core` | constants, status, layer enums, handles, `ctx`, `ctx_init/shutdown` |
| `instance` | instance, debug utils, physical device pick (discrete preferred, any Vulkan 1.3 fallback) |
| `device` | feature bitfield → `pNext` chain, verified; queues incl. dedicated transfer family if present |
| `mem` | VMA glue + three lifetime domains (§5.1) |
| `buf` | buffers: create/destroy/map/copy, transient ring push |
| `img` | images: create, upload via staging ring + transition, explicit barrier |
| `res` | registry, generational handles, deferred destroy, leak gate |
| `bindless` | N root sets, per-slot dirty bitsets/counts, batched update scratch, slot ids, placeholders (§6) |
| `bindings` | **generated** SPIR-V reflection output (D10/D16) — never hand-edited |
| `spv` | program create from SPIR-V bytes, destroy |
| `pipe` | pipeline recipe → `VkPipeline` (graphics + compute), no spec consts (D17) |
| `pass` | dynamic-rendering `pass_desc`; no `VkRenderPass` exists |
| `cmd` | command pool/buffer, frame flow helpers (`ctx.hot.active_cmd` / `frames[slot].cmd`) |
| `sync` | timeline semaphore, binary sems, submission values |
| `target` | render target = views + depth; offscreen and swapchain alike |
| `swapchain` | acquire/present, resize, minimize suspend, oldSwapchain/present fences/fallback |
| `surface` | callback-created caller-owned `VkSurfaceKHR`; no public handle (D2) |

Dependencies, all the layer's problem and none of `mu_lib`'s:

- **Vulkan-Headers v1.4.309** — **[verified]** cloneable; vendored into
  `mu_vk/third_party/Vulkan-Headers/`.
- **volk** (`volk.h`/`volk.c`) — vendored into `mu_vk/third_party/volk/`; it
  loads `libvulkan.so.1` at runtime via dlopen and provides the dispatch table.
  No `-lvulkan`/`-l:libvulkan.so.1` link dependency (D18).
- **VMA `vk_mem_alloc.h`** — **[verified]** reachable, 776,662 B; vendored into
  `mu_vk/third_party/vma/`. C++ leaning, so only inside the implementation
  block of the single header, never in declarations (§10).
- **GLFW source** — vendored into `mu_vk/third_party/glfw/` for the **demo
  target only**; never included by the layer header or tests (D30).
- **slangc** v2026.24.2 — optional build-time only, for `mu_vk/shaders/*.slang`
  and `gen_bindings` reflection.

> **Loader trap retained from pass 1:** never write `#define VK_NO_PROTOTYPES 0`
> — the header tests `defined`, not truthiness. With volk the implementation
> uses volk's dispatch table; no Vulkan prototypes are called directly.

**Build targets** (`mu_vk/Makefile` primary; CMake wrapper later — D7):

| Target | Gate |
|---|---|
| `check` | correctness: `-std=c99 -O2 -Wall -Wextra -Werror -fno-strict-aliasing` |
| `headers` | `mu_vk.h` compiles standalone in C99 / C11 / C++14 (declarations only) |
| `test-headless` | boots whatever ICD exists, runs boot + offscreen + leak + swapchain-policy tests |
| `bench` | `-std=c11 -O3 -DNDEBUG` (optional `-flto`), `mu_bench` numbers for §11 |
| `shaders` | `slangc` gate on `mu_vk/shaders` (own minimal shaders; `mu/shaders` ignored) |
| `bindings-check` | regenerate `bindings.h` from SPIR-V; fail on diff |
| `demo` | GLFW triangle demo (compile-only in this headless sandbox) |

## 3. Naming and type contract (root AGENTS.md applied to Vulkan)

| Root rule | Here |
|---|---|
| 17 create/init | `buffer_create()` allocates GPU memory and returns a handle. `ctx_init()` only initialises caller-provided stack storage. Destroyers are `buffer_destroy()`, `image_destroy()`, shutdown is `ctx_shutdown()`. |
| 18 `num_` | `num_slots()`, `num_live_resources()`, `num_draws()` |
| 21 `_bytes` | `size_bytes`, `offset_bytes`, `map_size_bytes` — never `size` (reads as element count) |
| 2 IDs over pointers | the app never stores a `VkBuffer`; it stores `buffer` = 8-byte handle |
| ABI ≤16 B by value | `buffer`/`image`/`target` handles are 8 B (`uint64_t`) → pass/return by value |
| fixed-width | every GPU-facing struct uses `uint32_t/int32_t/uint64_t`, never `int` |
| 64 B align hot arrays | draw/slot tables are `MU_ALIGN(64)` |
| 4 contracts not null chains | `MU_ASSERT(buffer_valid(dev, h))` at boundaries; setup failure is `MU_PANIC`, recoverable failure returns `false`/`VK_...` |
| 16 name the value | `MU_VK_MAX_TEXTURE_SLOTS`, `MU_VK_PUSH_BYTES`, `MU_VK_MAX_COLOR_ATTACHMENTS` as named constants, not scattered literals |
| 13 prefer mu | the containers used are: `mu_array` (`array_push/size/reserve/free`), `mu_span`, `mu_handle_pool`, `mu_bulk_storage`, `mu_id_pool`, `mu_frame_allocator`, `mu_scratch`, `mu_deferred_free`, `mu_sparse_set`, `mu_bench`, `mu_log`, `mu_pcg`. **No new container types.** |

Handle type, built on the existing `mu_handle_t` (`uint64_t` = index+gen,
`mu_handle_make/index/gen` in `mu_handle_pool.h`) — never a bare typedef of `uint32_t`,
because use-after-destroy is the specific bug this layer must catch in debug:

```c
/* core.h */
typedef struct buffer { mu_handle_t h; } buffer;   /* 8 B, by value */
typedef struct image  { mu_handle_t h; } image;
typedef struct target { mu_handle_t h; } target;
MU_STATIC_ASSERT(sizeof(buffer) == 8, "handle must stay 8B for SysV by-value ABI");
```

Why distinct structs instead of one `mu_handle_t` alias: the C compiler then refuses
`bind_image(dev, buf)` at no runtime cost. One wrapper struct per resource kind
is the only place this design "spends" type ceremony, and it buys a whole class of bug.

---

## 4. Enemy #1 — the setup code

### 4.1 Feature request as bitfields, `pNext` built for you

The single most repeated 40 lines in any Vulkan codebase is
`VkPhysicalDeviceFeatures2` + a chain of 6 version structs to ask for 6 booleans. Here:

```c
/* core section of mu_vk.h — request what you want with one word per domain. */
enum {
    MU_VK_FEATURE_SYNCHRONIZATION2 = 1u << 0,
    MU_VK_FEATURE_DYNAMIC_RENDERING = 1u << 1,
    MU_VK_FEATURE_TIMELINE_SEMAPHORE = 1u << 2,
    MU_VK_FEATURE_BUFFER_DEVICE_ADDRESS = 1u << 3,
    MU_VK_FEATURE_DESCRIPTOR_INDEXING = 1u << 4,
    MU_VK_FEATURE_16BIT_STORAGE = 1u << 5,
    MU_VK_FEATURE_FULL_DRAW_INDEX32 = 1u << 6,
    MU_VK_FEATURE_MAINTENANCE4 = 1u << 8,
    MU_VK_FEATURE_EXTENDED_DYNAMIC_STATE2 = 1u << 9,
    MU_VK_FEATURE_MAINTENANCE5 = 1u << 10, /* opt-in extension */
    MU_VK_FEATURES_REQUIRED_DEFAULT =
        MU_VK_FEATURE_SYNCHRONIZATION2 | MU_VK_FEATURE_DYNAMIC_RENDERING |
        MU_VK_FEATURE_TIMELINE_SEMAPHORE | MU_VK_FEATURE_DESCRIPTOR_INDEXING |
        MU_VK_FEATURE_16BIT_STORAGE,
};

typedef bool (*mu_vk_surface_create_fn)(const ctx *c, void *user,
                                        VkSurfaceKHR *out_surface);

typedef struct ctx_desc {
    uint32_t   want_features;        /* MU_VK_FEATURE_*; 0 => REQUIRED_DEFAULT */
    uint32_t   want_ext_bits;        /* MU_VK_EXT_*; SWAPCHAIN for windows    */
    const char *const *instance_extensions; /* GLFW surface extensions       */
    uint32_t   num_instance_extensions;
    const char *const *device_extensions;
    uint32_t   num_device_extensions;
    mu_vk_surface_create_fn create_surface; /* optional; required for swapchain */
    void      *surface_user;
    DeviceType prefer_type;          /* 0 => DISCRETE, fallback any 1.3      */
    bool       enable_validation;    /* debug: enable if layer present       */
    uint64_t   uniform_ring_bytes;   /* 0 => default 256 KiB (total)         */
    uint64_t   vertex_ring_bytes;    /* 0 => default 12 MiB (total)          */
    uint64_t   staging_ring_bytes;   /* 0 => default 24 MiB (total)          */
    uint32_t   max_image_slots;      /* 0 => 4096                            */
    uint32_t   max_buffer_slots;     /* 0 => 4096                            */
    uint32_t   max_samplers;         /* 0 => 16                              */
    uint32_t   max_pending_uploads;  /* 0 => 1024                            */
    uint32_t   delete_queue_capacity;/* 0 => 1024                            */
    uint32_t   max_retire_records;   /* 0 => 1024                            */
    const char *app_name;
    uint32_t   app_version;
    void      *user_pNext;           /* escape hatch, always last            */
} ctx_desc;

bool ctx_init(ctx *c, const ctx_desc *desc);   /* full public ctx in header design */
void ctx_shutdown(ctx *c);                     /* idempotent */
void ctx_wait_idle(ctx *c);
```

`ctx` is one transparent, stack-allocated public struct (no `device`, no hidden
accessors); `ctx_init` creates instance, invokes `create_surface` if provided
(before device/queue selection, using the instance just created), selects the
present queue for that surface, picks a physical **candidate filtered by every
required feature, extension, subfeature and descriptor limit** (prefer
`prefer_type`, then any qualifying Vulkan 1.3 device including lavapipe),
stores the enabled `feature_chain` (core, v11, v12, v13, maintenance5, eds2,
optional swapchain_maintenance1) in `device_state`, builds and **verifies** the
`pNext` chain, and `MU_PANIC`s naming any missing requested feature/extension/
limit. Only the five `REQUIRED_DEFAULT` bits are mandatory; maintenance5, EDS2,
BDA, full_draw_index32 and swapchain_maintenance1 are opt-in. There is no
pipeline cache (D3) and no imageless-framebuffer feature (dynamic rendering has
no framebuffers). `user_pNext` is appended last; chaining one of the layer-owned
structs is UB and `MU_ASSERT`s in debug. Exact feature-bit → Vulkan field mapping
and descriptor-indexing subfeatures/limits are in `HEADER_DESIGN.md` §3.3.

**Feature/device validation (pass 4):** descriptor indexing is not one boolean
at runtime: enable and verify `shaderSampledImageArrayNonUniformIndexing`,
`shaderStorageBufferArrayNonUniformIndexing`,
`descriptorBindingPartiallyBound`; 16-bit storage maps to
`storageBuffer16BitAccess` + `uniformAndStorageBuffer16BitAccess`; EDS2 and
maintenance5 map to their extension feature structs. Query descriptor limits
(`maxPerStageDescriptorSampledImages`, `...Samplers`,
`...StorageBuffers`, `maxDescriptorSet...`) and `vkGetDescriptorSetLayoutSupport`
for the root layout at boot; skip candidates that fail and report the missing
item by name. Complete struct, nested hot/cold state layout and signatures are
in `mu_vk/HEADER_DESIGN.md` §5.

### 4.2 Dynamic rendering deletes a third of the boilerplate

Vulkan 1.3 makes `VK_KHR_dynamic_rendering` core, so **there is no `VkRenderPass` and
no `VkFramebuffer` in this design at all**. A pass is a POD described where it is used:

```c
#define MU_VK_MAX_COLOR_ATTACHMENTS 8u

typedef struct pass_desc {
    target      target;                          /* required; offscreen or swapchain */
    LoadOp      color_load[MU_VK_MAX_COLOR_ATTACHMENTS];      /* 0 => CLEAR       */
    float       clear_color[MU_VK_MAX_COLOR_ATTACHMENTS][4];  /* 0 => black       */
    StoreOp     color_store[MU_VK_MAX_COLOR_ATTACHMENTS];      /* 0 => STORE       */
    ImageLayout color_final_layouts[MU_VK_MAX_COLOR_ATTACHMENTS]; /* 0 => default */
    LoadOp      depth_load;                      /* 0 => CLEAR                       */
    float       depth_clear;                     /* 0 => 0.0 (reverse-Z far)         */
    StoreOp     depth_store;                     /* 0 => STORE                       */
    ImageLayout depth_final_layout;              /* 0 => target default              */
} pass_desc;

void pass_begin(cmd *cmd, const pass_desc *desc);
void pass_end(cmd *cmd);
```

A zero-initialised `pass_desc` (except `target`) is the valid "clear every
attachment and keep all results" pass; `color_final_layouts[i] ==
LAYOUT_UNDEFINED` or `depth_final_layout == LAYOUT_UNDEFINED` means the target's
documented default (swapchain: `PRESENT_SRC_KHR`; offscreen: default layout
recorded in `target_info`), while a non-zero value is the explicit override per
D1. `STORE_OP_DONT_CARE` (opt-in) lets transient attachment contents die; zero
is `STORE`, so zero-init still preserves results. Passes take the `target`
directly so offscreen and swapchain passes are identical without exposing
per-swapchain-image handles. The number of objects the app must name to draw into
an image goes from `renderPass + framebuffer + 2 subpass deps + barrier` to **one
struct**.

Explicit barriers use the compact array API (header §6.2): layer-owned Stage and
Access flags, `image_barrier`/`buffer_barrier` arrays, one
`vkCmdPipelineBarrier2` per `cmd_barrier`, and a CPU-side image-layout mirror
supplying `oldLayout` (updated by create/upload/pass/barrier/recreate). Rejected
alternatives and reasons are in §15b (D41).

### 4.3 One pipeline recipe (rewritten in design pass 2 — the first version was wrong)

**The hole in pass 1:** the recipe had no attachment formats. With dynamic rendering
there is **no `VkRenderPass` to carry them**, so `vkCreateGraphicsPipelines` needs them
via `VkPipelineRenderingCreateInfo` — a pipeline is only valid against the exact formats
it was created with, and mismatching the pass is undefined behaviour, not an error you
get back. Pass 1's struct could not express that at all. Fixed below.

```c
typedef struct vertex_stream {
    uint32_t stride_bytes;      /* rule 21: bytes, not elements            */
    uint32_t divisor;           /* 0 => per-vertex, else per-instance     */
} vertex_stream;

typedef struct vertex_attr {               /* layer-owned: no Vk* in app API */
    uint32_t location;
    uint32_t binding;
    Format   format;
    uint32_t offset_bytes;
} vertex_attr;

typedef struct vertex_desc {
    uint32_t num_streams;                       /* rule 18                  */
    vertex_stream streams[MU_VK_MAX_VERTEX_STREAMS];
    uint32_t num_attrs;
    vertex_attr attrs[MU_VK_MAX_VERTEX_ATTRS];
    VertexBuiltin builtin;        /* 0 => VERTEX_BUILTIN_NONE: fullscreen tri */
} vertex_desc;

/* Built-ins: VERTEX_BUILTIN_NONE (no input, fullscreen triangle),
 * VERTEX_BUILTIN_PACKED (1 stream, pos/normal/uv/material),
 * VERTEX_BUILTIN_DRAW2D (stream0 = mu_pos2d 8 B, stream1 = mu_attr2d 12 B,
 * 16-bit indices; sizes static-asserted in mu/mu_draw2d.h). */

typedef enum Blend {
    BLEND_NONE = 0,         /* opaque; zero-init default                         */
    BLEND_ALPHA,            /* SRC_ALPHA / ONE_MINUS_SRC_ALPHA                    */
    BLEND_ADD,
    BLEND_MULTIPLY,
    BLEND_PREMULT,          /* ONE / ONE_MINUS_SRC_ALPHA                          */
    BLEND_EXPLICIT
} Blend;

typedef struct pipeline_desc {
    program    program;                 /* vs+fs, already loaded bytes */
    /* ---- attachment contract: MUST match the pass this is recorded in ---- */
    uint32_t         num_colors;
    Format           color_formats[MU_VK_MAX_COLOR_ATTACHMENTS];
    Format           depth_format;            /* FORMAT_UNDEFINED => none     */
    uint32_t         sample_count;            /* 0 => 1                       */
    /* ---- fixed function, collapsed to the parts that are decisions ------- */
    vertex_desc vertex;
    Blend            blend[MU_VK_MAX_COLOR_ATTACHMENTS]; /* 0 => BLEND_NONE   */
    PrimitiveTopology topology;               /* 0 => triangles               */
    CullMode          cull;                   /* 0 => back                    */
    uint32_t          rasterizer_discard : 1; /* shadow volumes / depth-only  */
    CompareOp         depth_compare;          /* 0 => GREATER (reverse-Z, 7b) */
    uint32_t          depth_write_off : 1;    /* 0 => depth write enabled     */
    uint32_t          depth_bias_enable : 1;  /* nilo_toon's Z-offset needs it */
    float             depth_constant_bias;
    float             depth_slope_bias;
    uint32_t          stencil : 1;
    PolygonMode       polygon;                /* 0 => fill; wireframe debug   */
} pipeline_desc;

bool pipeline_create(ctx *ctx, const pipeline_desc *desc, pipeline *out_pipe);
void pipeline_destroy(ctx *ctx, pipeline p);
/* Debug builds only: refuse to record a pipeline into a pass whose formats differ. */
bool pipeline_matches_pass(const pipeline *p, const pass_desc *pass);
```

All enums that need a sane zero value use layer numbering starting at 0
(`Format`/`ImageLayout`/`Aspect` mirror `VK_*` values directly; `LoadOp`,
`PrimitiveTopology`, `CullMode`, `CompareOp`, `PolygonMode`, `Blend` use
layer-defined 0-defaults, converted once at create). This fixes pass-1's
contradiction where `VkPrimitiveTopology` 0 is points, `VkCullModeFlags` 0 is
none, and `VkCompareOp` 0 is NEVER although the text promised zero = triangles /
back / GREATER.

Four further decisions, each removing setup rather than adding it:

1. **No `layout` field.** With one bindless root set (§6) there is **one
   `VkPipelineLayout`**, shared by graphics and compute pipelines, created at
   boot with push-constant range `stageFlags = VK_SHADER_STAGE_ALL`. The recipe
   cannot get the layout wrong, and the app never sees the word `layout`.
2. **`pipeline_desc` is zero-init-valid** (except `program`) for "opaque,
   reverse-Z, depth-write, no blend, no vertex input (fullscreen triangle),
   triangles, 1 sample". `depth_write_off` is used instead of `depth_write` so zero
   means depth write ON. Vertex input zero = `VERTEX_BUILTIN_NONE` (fullscreen
   triangle), not packed input; set `VERTEX_BUILTIN_PACKED` explicitly for mesh
   pipelines. This property is asserted in the tests.
3. **Creation is a load-time act, enforced.** D3 says no cache and no implicit
   recreation, so a PSO create at frame time is a hitch the app caused. Debug
   `pipeline_create` asserts no frame is in flight, and debug builds attach
   `VK_EXT_pipeline_creation_feedback` and log the **measured** create cost in ms.
4. **Dynamic state is queried, not assumed.** Viewport/scissor *set-with-count* is
   1.3, but per-draw `blendEnable` / `depthBiasEnable` come from
   `VK_EXT_extended_dynamic_state2`. The layer reads
   `VkPhysicalDeviceVulkan13Features` and the EDS2 feature struct at boot and records
   which path it got; §11 counts state-change calls so the fallback is measured rather
   than silently worse.

**D17:** `spec_consts` is deleted from `pipeline_desc`; `bindings.h` is the single
source of truth for launch/format constants.

What the recipe still does **not** do: hash recipes into a cache (D3: none), or expose
`VkPipelineRasterizationStateCreateInfo` / `…DepthStencil…` / `…ColorBlend…` as nested
structs. The layer fills those ten structs from the fields above; that translation *is*
the product.

### 4.4 Setup cost is a metric, not a vibe

The gate in §11 counts lines-to-first-triangle and **how many `Vk*` types the app
must name** (target: zero outside `*` wrappers). A layer that hides Vulkan but
leaks `VkImageView` through its API has not solved the problem you described.

---

## 5. Enemy #2 — resource management

### 5.1 Three lifetime domains, one allocator strategy each (root rule 11)

| Domain | Backing | Allocation happens | Destroy happens |
|---|---|---|---|
| **boot** | VMA, `VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT` | before frame 1 | before shutdown |
| **persistent** | VMA device-local (textures, meshes, RTs) | asset load / hot path with pool warm | timeline-keyed `mu_deferred_free` queue |
| **transient (per-frame)** | **one ring per buffer usage** (D9): uniform + vertex device-local rings, host-visible staging ring; bump cursor from `mu_frame_allocator` | never — cursor reset only | never |

The transient row is the load-bearing one: `vkAllocateMemory` inside a frame is banned
outright. A frame-lane arena hands out offsets into a preallocated ring; the ring's
write cursor only advances up to the tail the GPU has finished with (fence/timeline
tracked). **D5 policy:** when a ring is full, debug builds `MU_PANIC`; release returns
`false` from `uniform_push`/`vertex_push` and the caller degrades or drops the frame.

Ring size policy (D27): compile-time defaults `MU_VK_RING_UNIFORM_DEFAULT_BYTES`
(256 KiB), `MU_VK_RING_VERTEX_DEFAULT_BYTES` (12 MiB), `MU_VK_RING_STAGING_DEFAULT_BYTES`
(24 MiB), all **total** ring sizes split across the 3 in-flight frames (≈85 KiB /
4 MiB / 8 MiB per frame). Each is overridable at runtime in `ctx_desc` (`0` = use
default). Costs on a discrete GPU: uniform + vertex rings are device-local VRAM
(~12.25 MiB total), staging is host-visible RAM (~24 MiB total); on lavapipe /
integrated all are system RAM. Rationale for compile-time defaults + runtime overrides:
fixed budgets and zero invalid configs in the common case, while tests can pass tiny
rings to exercise the overrun path and apps can tune per device.

`mu_frame_allocator` is already lane-shaped — `mu_frame_allocator_init(f, bytes_per_lane)`,
`begin_frame`, `current`, `alloc(f, size, alignment)` — so single-thread now (§1 D8) and
N lanes later cost nothing at call sites. That is the design reason to use it rather
than a plain bump pointer.

### 5.2 Deferred destruction is the whole footgun, so it is the default

Destroying a `VkBuffer`/`VkImage`/`VmaAllocation` that an in-flight frame still
references is undefined. The layer's `destroy` **never** destroys synchronously:
the handle dies immediately (generation bump), and the GPU object is pushed into
a **timeline-keyed** queue, freed when the completion value of the submission
that could reference it has passed.

`external/mu_lib/mu/mu_deferred_free.h` is redesigned (breaking change) from the
old frame-bucket bucket array into one keyed FIFO ring, so a single container
serves CPU frame delays and GPU timeline values:

```c
bool     mu_deferred_free_init(mu_deferred_free *q, uint32_t capacity,
                               mu_deferred_free_fn fn, void *user);
bool     mu_deferred_free_push(mu_deferred_free *q, uint64_t retire_value, void *ptr);
bool     mu_deferred_free_push_after(mu_deferred_free *q, uint64_t current,
                                     uint32_t delay, void *ptr); /* current + delay */
uint32_t mu_deferred_free_reap(mu_deferred_free *q, uint64_t completed_value);
bool     mu_deferred_free_reserve(mu_deferred_free *q, uint32_t capacity);
void     mu_deferred_free_drain(mu_deferred_free *q);
void     mu_deferred_free_destroy(mu_deferred_free *q);
```

Old `init(frames, ...)`, `push(ptr)`, `advance()` bucket API is removed; `mu_lib`
tests/docs are updated with keyed cases. Keys are non-decreasing; `reap`
pops the head while `retire_value <= completed_value` and invokes the callback.

**Clock.** `frame_begin` waits the current slot's previous timeline value (skip
if never submitted; no unsigned `frame - N` subtraction), then reserves
`frame.timeline_value = ++counter` and `frame_submit` signals it on the timeline
semaphore. A destroy during recording tags that reserved value; a destroy outside
a frame tags `last_submitted_timeline`. `frame_end` reads
`vkGetSemaphoreCounterValue` (checking result) and calls `reap`. A
dropped/aborted frame uses `frame_abort`, which resets the command buffer,
submits an empty/layout-transition submit that waits the acquire semaphore and
signals the reserved timeline value (and present semaphore), presents if
swapchain, then finishes frame (reap) just like `frame_end`; offscreen skips
present. Keys are non-decreasing (debug assert); values strictly increase;
device/surface lost maps to status and device lost poisons ctx.

**Payload.** The queue stores one `void *`; that pointer cannot be the handle
slot because the slot is reused immediately. The layer allocates a **retire
record** from a preallocated pool

```c
typedef struct retire_record {
    uint8_t kind;
    /* union of { VkBuffer, VmaAllocation } / { VkImage, VmaAllocation } / ... */
} retire_record;
```

pushes its **index token** (not a raw pointer: `frame_begin` growth may
reallocate/move the record array), frees the handle, and the reap callback
destroys the Vk/VMA object and returns the record to the free list. No `malloc`
on the frame path.

**Growth and overflow.** Defaults: 1024 queue entries, 1024 retire records
(≈60–70 KiB resident), overridable in `ctx_desc`. At `frame_begin`, growth to
`max(capacity, previous_peak * 2)` happens only at that safe point. Mid-frame
overflow is `MU_PANIC` in debug; in release it waits/reaps oldest completed
entries and grows at the next `frame_begin`. At shutdown `ctx_wait_idle` then
`drain()` retires everything.

```c
void buffer_destroy(ctx *c, buffer b) {
    buffer_slot *s = buffer_slot_of(c, b);        /* generation-checked */
    retire_record *r = retire_alloc(&c->deletes); /* preallocated free-list */
    *r = (retire_record){ .kind = RETIRE_BUFFER, .buf = s->buf, .alloc = s->alloc };
    mu_deferred_free_push(&c->deletes.queue, delete_clock(c), retire_token(r));
    mu_handle_pool_free(&c->buffers, b.h);        /* gen++ => stale handle dies now */
}
```

Reusable bindless slot ids are tied to the same retire clock: an id is not
handed out again until the timeline value using it has completed.

Corollary that must be true and is testable: after `destroy`, every stale handle
for that slot fails `mu_handle_pool_valid()` in debug rather than aliasing a new
resource. That is exactly what `mu_handle_t`'s generation field is for;
`test/t_leak.c` asserts it.

### 5.3 Registry, with a leak gate you can actually run

One typed pool per resource kind (`mu_handle_pool` — `init(elem_size, initial_cap)`,
`alloc(init_elem)`, `resolve`, `get`, `valid`) holding `VkBuffer + VmaAllocation +
size_bytes + owner_tag + debug_name`. Debug builds:

- every resource is named via `VK_EXT_debug_utils` `vkSetDebugUtilsObjectNameEXT`, so
  Validation Errors and RenderDoc say `tex.albedo_2k`, not `VkImage 0x55f...`;
- `ctx_shutdown()` asserts each pool `num_live == 0` and prints the leaks with
  their owner tag. A layer that can say "these 4 images leaked from `asset/font`" turns
  a day of hunting into a minute — this is what "resource management" is really about;
- VMA statistics (`VmaPoolInfo`/`vmaCalculateStatistics`) are pulled once per frame in
  debug into named counters, never per allocation.

### 5.4 Upload path (the boring 200 lines everyone writes differently)

`image_upload(ctx, image, const image_upload_desc *desc)` (header §6.1) is the only
high-level upload: `mip_level`, `array_layer`, `offset[3]`, `extent[3]` (0 =
remaining to edge), `row_pitch_bytes` (0 = tightly packed), pixels and
`size_bytes`; validates bounds/usage/format and image has
`VK_IMAGE_USAGE_TRANSFER_DST_BIT`. It copies the source bytes into the staging
ring (`VK_BUFFER_USAGE_TRANSFER_SRC_BIT`, host-visible|coherent) **immediately**,
so the caller may free/reuse the source after return, and appends a preallocated
pending-upload record (capacity `MU_VK_MAX_PENDING_UPLOADS` default 1024,
overridable in `ctx_desc`). If a frame is active the record appends
`vkCmdCopyBufferToImage` + layout transition/barrier to that frame's command
buffer; outside a frame it is batched at the next `frame_begin` into that
frame's command buffer. Transfer completes on the **graphics frame command
buffer/queue** (with `TRANSFER_DST -> SHADER_READ_ONLY_OPTIMAL` barrier, or
target layout), updates the layout mirror, and returns `STATUS_OK`,
`STATUS_RING_FULL` (staging ring or pending list full; debug assert for
bad-param), or `STATUS_BAD_PARAM`. No per-image host stall, no `vkQueueWaitIdle`
in a frame path. The dedicated transfer queue family (if present) is created
but reserved for future explicit transfers; v1 uploads never use it because a
transfer queue would need its own command buffer/submission, semaphore/ownership
handoff and queue-family release/acquire barriers or concurrent sharing.

Explicit barriers use `cmd_barrier(ctx, &barrier_desc)` with compact
`image_barrier`/`buffer_barrier` arrays and layer-owned `Stage`/`Access` flags;
`oldLayout` comes from the layer's per-image layout mirror. A layer where you
can forget the barrier has not solved resource management either — the API is
explicit, but the app never tracks `oldLayout` manually.

---

## 6. Bindless slot model (rewritten pass 4 — pass 1 and pass 3 both raced)

**The bug in pass 1.** It said "one root descriptor set, bound once per frame,
`UPDATE_AFTER_BIND`, update slots freely." That is illegal: you may not write a
descriptor that a frame **still in flight** is reading. `UPDATE_AFTER_BIND` permits the
write; it does not make the write safe.

**The bug still in pass 3.** Pass 2 introduced 3 frame sets, but pass 3 still
said to flush dirty slots into **all 3 sets at `frame_begin`**. At `frame_begin`
only the current slot was waited for; the other two sets can still be read by
the other two in-flight frames. Writing them is the same race multiplied by 3.

**The pass-4 fix — per-slot dirty bitsets, flush only the freed slot's set:**

```
boot:     create MU_VK_FRAMES_IN_FLIGHT (=3) descriptor sets, identical layout,
          all slots pre-filled with a placeholder (see below); allocate 3 dirty
          bitsets per kind + counts + one update-scratch block.
change:   bind/unbind sets that slot id in ALL 3 bitsets/counts (O(1), 1 bit).
frame N:  frame_begin(slot): wait that slot's previous timeline value
          then if slot bitsets dirty:
              build VkWriteDescriptorSet entries from unique set bits
              ONE vkUpdateDescriptorSets call for ALL dirty images+buffers+samplers
              clear ONLY that slot's bitsets
          vkCmdBindDescriptorSets(root_set[frame_slot]) once per pass_begin.
draw:     push constants + dynamic UBO/ring binds (see §6.7 / header).
```

Optional `bindless_flush(ctx)` (only before the frame's first `pass_begin`) flushes
the current slot immediately with the same one-call path; binds/unbinds made
during recording otherwise become visible at the next `frame_begin` for each
slot (each slot catches up on its own next turn).

Why this shape, feature by feature:

| Piece | Choice | Why / rejected alternative |
|---|---|---|
| Dirty tracking | per-slot **dirty bitsets + counts** (`uint64_t[]` per kind, boot allocated; 4096 slots = 64 words) | O(1) bit set in 3 tiny arrays; clean slot checks count and does zero scan; dirty slot scans 64 words only. Rejected: one global dirty set (lagging slots miss changes); per-slot `mu_sparse_set` (3 larger scattered arrays; not needed for 4096); change log + per-slot cursors (duplicate entries need coalescing scratch, log lifetime covers 3 slots/grows) |
| Bound validation | a `mu_sparse_set` of *live-bound* slots in debug | debug-only check "is slot N actually bound before a draw that references N"; release compiles out |
| Frame sets | 3 sets; **only `sets[frame_slot]` written after that slot's wait** | makes `UPDATE_AFTER_BIND` **unnecessary** → drop it. We keep `PARTIALLY_BOUND` only. Rejected: write all 3 sets (pending-frame race); `UPDATE_AFTER_BIND` (does not make concurrent read/write safe; extra flags/driver slow paths) |
| Update calls | **one** `vkUpdateDescriptorSets` call per dirty slot containing all dirty image/buffer/sampler writes; boot-allocated scratch sized to capacities | API calls and write entries are separate costs: clean frame = 0 calls / 0 writes; dirty flush = 1 call / unique-slot writes. Rejected: one call per slot/kind/entry (more host call overhead for same writes) |
| Optional flush | `bindless_flush()` before first `pass_begin` for same-frame visibility | costs the same as next frame's auto-flush only when invoked; no cost if unused. Rejected: always update mid-frame (unsafe after bind/pending); no way to see recording-time changes until next frame (some users may need it) |
| Cost | unique dirty slots × one `VkWriteDescriptorSet` entry | bounded by *what changed*, not by capacity; one batched call per flush. A frame that changes nothing issues **zero** descriptor calls |
| Image slots | `mu_id_pool_create_id` **[verified]** | recycled integer index; `mu_id_pool.h` documents itself as for "bindless slots" |
| Array / atlas ranges | `mu_id_pool_create_range_id(&pool, &id, count)` **[verified]** | bindless needs contiguous ranges for `Texture2DArray`-style access; a flat id allocator cannot give that |
| Slot release | a slot is **not** reusable until its owner's retire timeline value has passed | the subtle one: freeing the index early lets a new texture land in a descriptor that an in-flight frame still resolves. Reuse is therefore tied to the same `mu_deferred_free` retire clock as §5.2, not to the destroy call |
| Unbind API | typed `image_unbind`, `buffer_unbind`, `sampler_unbind` | rejects a single ambiguous `slot_unbind(slot)` (image/buffer slot ids overlap) and encoded kind bits (shader slot ids stay plain per-kind indices) |
| Feature validation | enable/verify `descriptorIndexing` + `shaderSampledImageArrayNonUniformIndexing`, `shaderStorageBufferArrayNonUniformIndexing`, `descriptorBindingPartiallyBound`; check descriptor limits + `vkGetDescriptorSetLayoutSupport` at boot | rejected assuming Vulkan 1.3 implies subfeatures/limits; missing item reported by name before device selection |

**Decoupled samplers, not combined image samplers.** Pass 1 said "combined image sampler
+ 16 baked samplers", which is quietly wrong: with a combined descriptor, the *same
texture* filtered two different ways needs two slots, so capacity becomes
textures × samplers. Using `VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE` for the image array plus a
separate small `VK_DESCRIPTOR_TYPE_SAMPLER` array keeps slot cost linear in textures.
`mu/shaders/shadows.slang`'s `mu_pcf_bilinear(Texture2D<float>, SamplerComparisonState, …)`
**[verified signature]** already takes the sampler as a separate argument, so the shader
library is written for the decoupled model either way.
**D15 resolved:** v1 uses the decoupled model (`SAMPLED_IMAGE` array + separate
`SAMPLER` array of 16). The caveat remains real: on some mobile GPUs a separate sampler
costs an extra address translation. Measure `fs_pbr` both ways on the RX 9070 XT later
before treating the choice as universally optimal (root rule 14); no v1 blocker.

**Placeholders, so an unbound read is visible instead of undefined.** At boot every image
slot gets a 1×1 **magenta/white checker** and every buffer slot a zero-filled buffer, and
`layout` is set to `SHADER_READ_ONLY_OPTIMAL`. Reason: bindless never gives you a
validation error for reading slot 4011 that nothing bound — you get whatever memory the
descriptor happened to reference. A magenta square on screen is a bug report you can see;
an uninitialised read is a week.

**Capacity and its CPU footprint, stated so it can be questioned.**
Defaults `MU_VK_MAX_IMAGE_SLOTS = 4096`, `MU_VK_MAX_BUFFER_SLOTS = 4096`,
`MU_VK_MAX_SAMPLERS = 16`, each overridable in `ctx_desc` (`0` = default). The CPU
mirror is one
`MU_ALIGN(64)` array of `{ handle, view_or_buffer, layout, kind_bits, owner_tag }`
≈ 24 B/slot → **~96 KB per array, ~200 KB total, resident from boot**. The
dirty bitsets are tiny (4096 slots → 64 `uint64_t` = 512 B per kind per slot; 3
slots × 2 big kinds ≈ 3 KiB), plus one boot-allocated update-scratch block
sized to the effective capacities (worst case writes = all image+buffer+sampler
slots). That is the price of O(1) index-addressed validation plus allocation-free
batched updates, and §11 reports both RSS and flush calls/writes separately so
nobody pays it by accident.

### 6b. The mirror is generated, not hand-written (D10/D16)

**Scope (pass 2):** `external/mu_lib/mu/shaders` is **ignored** in this project;
the layer carries its own minimal Slang shaders in `mu_vk/shaders/`. The
generator and `bindings.h` apply to those shaders. When `mu/shaders` is
revisited later, the same generator applies to it.

**Problem:** CPU C structs and GPU Slang/SPIR-V structs independently encode the
same contract (push-constant offsets/size, descriptor binding indices and array
sizes, launch sizes, format constants, vertex/G-buffer byte layouts). A shader
edit that reorders or pads a struct otherwise compiles cleanly on both sides and
silently reads/writes wrong bytes.

**D10 resolved — scoped constants + layouts:**
- generate constants the shaders use (`MU_WG_*`, format constants);
- generate push-constant struct field offsets and total `size_bytes`, descriptor
  binding indices and descriptor array sizes;
- generate `MU_STATIC_ASSERT`s tying hand-written CPU mirror structs to the
  reflected sizes/offsets, so drift is a compile error;
- generate vertex/G-buffer packed byte layouts **only** for explicitly laid-out
  records the CPU writes; CPU-only facts (vertex stream assignment/formats in
  `pipeline_desc`) are covered by generated asserts where the shader declares
  `location` attributes.
- not full generic reflection: no generated replacement C types for every struct.

**D16 resolved — reflect compiled SPIR-V**, not the Slang AST: SPIR-V gives the
binding that survived optimization. Unused fields disappearing from SPIR-V is
expected; removing them from the CPU mirror then surfaces as a failed assert.
The generator emits only what survived, and the generated header is committed
and diffed by `make bindings-check`.

```
mu_vk/shaders/*.slang --slangc--> spirv/ + [gen_bindings.cpp] SPIR-V reflection
                                          |
                                          +--> mu_vk/generated/bindings.h
                                               (generated, committed, diff-checked)
```

- `mu_vk/tools/gen_bindings.cpp` — build-time C++ host tool using `slang.h`
  from slang v2026.24.2 (present locally **[verified]**), reflecting the
  compiled SPIR-V. Layer itself stays SPIR-V-agnostic and C99-clean.
- `bindings.h` is regenerated then reviewed; `make bindings-check` fails on a
  non-empty diff.
- `test/t_record_cost`/tests compile against generated asserts; drift is caught
  at build time, not as a black screen.
- Cost: `libslang` is a build-time dependency only (~30 MB) and the tool is C++;
  acceptable tooling rule as with `mu_audio.h`/miniaudio.

## 7. Frame flow

```
frame_begin(ctx, t)            grow delete queue/record pool if previous peak higher
    |                          poison check; if swapchain suspended -> NOT_READY
    |                          wait THIS slot's previous timeline value (skip first use)
    |                          acquire swapchain image (sync2; status mapping;
    |                          OOD/TIMEOUT return before reserving timeline)
    v                          reserve frames[slot].timeline_value = ++counter
[ app records ]               reset transient arena/ring cursors (no alloc)
                              flush dirty bindless bitsets for THIS slot only:
                                one vkUpdateDescriptorSets call (0 if clean)
                              apply pending uploads in this frame's CB
                              pass_begin -> bind root set (once)
                              -> bind program (only on change)
                              -> push constants + dynamic UBO/ring binds
                              -> draw / dispatch
                              -> pass_end
frame_submit(ctx)             one vkQueueSubmit2: wait acquire binary sem,
                              signal present binary sem (if swapchain)
                              + timeline sem (reserved value)
present(ctx)                  present; SUBOPTIMAL -> status/flag recreate,
                              OUT_OF_DATE -> status; never infer present completion
                              from the frame fence/timeline
frame_end(ctx)                read completed timeline (check result)
                              -> mu_deferred_free_reap(completed)
                              -> leak/stat counters, VMA stats (debug only)
```

Call order is `begin -> record -> submit -> present -> end` for swapchain
targets; offscreen targets skip `present`. If recording decides to drop the
unsubmitted frame (e.g. ring full in release), call `frame_abort(ctx)` before
`frame_submit`/`present`/`end`: it resets the command buffer, submits an empty
(or image-to-present-layout transition) submission that waits the acquire
semaphore, signals the reserved timeline value and present semaphore, presents
the acquired image for a swapchain target (offscreen skips present), and
performs the reap half of `frame_end`. Wrong order or a dead handle is a debug
assert / `STATUS_BAD_STATE` in release.

Sync objects, all created at boot, all ring-shaped:
`VK_KHR_synchronization2` (1.3 core) `VkSemaphoreSubmitInfo` with **binary sems for
acquire→present** (swapchain's requirement) plus **one timeline sem** for
"GPU reached submission N", which is what the transient rings, frame-slot reuse
and the retire queue actually need. A timeline gives CPU-side `wait(value)`
without a per-frame fence pool — that is the reason it is in the design rather
than N fences. A dropped frame still advances/signals its reserved value so
entries keyed to it can reap. Waits use the slot's previous submitted value
(never unsigned `frame_id - N`, which underflows on first frames); timeline keys
are non-decreasing and strictly advancing; wait/get/submit results are checked.

Swapchain acquire status: `OUT_OF_DATE` means no image was acquired -> do not
submit/present/recreate blindly; return `STATUS_OUT_OF_DATE`, caller reattaches
(unless suspended/minimized). `SUBOPTIMAL` means an image was acquired -> finish
this frame, then reattach. `TIMEOUT`/`NOT_READY` skip; `SURFACE_LOST` returns
`STATUS_SURFACE_LOST`; `DEVICE_LOST` returns `STATUS_DEVICE_LOST` and poisons
ctx. Present maps `OUT_OF_DATE`/`SUBOPTIMAL` similarly and lost statuses as
above. Present completion is a WSI lifecycle, not the render fence: use
`VK_EXT_swapchain_maintenance1` present fences when enabled, else
`vkDeviceWaitIdle` before destroying a retired swapchain (§8).

Resize / minimize: `OUT_OF_DATE` is not an error. Policy: present/acquire returns
a status; the app recreates only swapchain + RTs whose extent changed
(`target_reattach`), transient rings untouched. `target_reattach(ctx, t, 0, 0)`
on a swapchain target is a deferred no-op that keeps the old target, marks
`suspended`, and returns `STATUS_NOT_READY`; `frame_begin` returns
`STATUS_NOT_READY` while suspended without touching slot/timeline state. A
positive extent reattaches (requery capabilities, create new with
`oldSwapchain = old`, then retire old). `OUT_OF_DATE` for minimize would invite
a recreate loop, `BAD_PARAM` would blame the app for a legitimate event, and
creating 0×0 is invalid Vulkan. That path has a test even in headless CI (§12).

---

## 7b. Clip space and depth — the layer must not invent a convention

The repo **already** committed to this and the renderer has to match it:

- `mu_math.h` ships `mu_mat4_perspective_zo` — documented as *"Right-handed,
  zero-to-one depth (D3D / Vulkan / Metal / WebGPU)"* — separate from the GL
  `[-1,1]` `mu_mat4_perspective` **[verified]**.
- Its comment states the Vulkan-specific part explicitly: *"Vulkan additionally wants
  the Y flip; apply it to the view matrix (or negate `r[5]`) at the call site so this
  stays the same projection every other API sees."* **[verified]** So the flip belongs to
  **this layer**, not to the projection function.
- The GPU side already has the helpers: `mu_uv_to_ndc_flipped` and `mu_ndc_to_uv` in
  `mu/shaders/dispatch.slang`, plus the `MU_NDC_TO_UV` mirror the shader README lists
  **[verified]**.

Three legal places to flip Y; exactly one may be chosen or you get a double-flipped
upside-down output and a bug hunt:

| Option | Cost | Notes |
|---|---|---|
| **negative `VkViewport.height`** | free | `VK_KHR_maintenance1`, **core in 1.2** → no extension, no ALU, no shader change. Keeps `mu_mat4_perspective_zo` identical to every other API. |
| negate `r[5]` per call site | free | what the `mu_math` comment suggests; pushes the decision to every caller — violates "one place" |
| flip in the shader | ~1 ALU per vertex | only sane for a debug pass; diverges from the CPU-side `MU_NDC_TO_UV` mirror |

**Adopted (was D8, resolved):** the viewport owns the flip (`VkViewport{ .y = (float)height,
.height = -(float)height }`, behind one `viewport_from_extent()`), which is also
what `dispatch.slang`'s "negated-Y viewport helpers" already assume, and `mu_math` stays
API-agnostic. This is D8 below — it looks cosmetic, and it is exactly the kind of thing
that costs an afternoon if left implicit.

**Adopted (was D4, resolved): reverse-Z** — clear `0.0`, compare `GREATER`, so the far
plane takes the float precision instead of the near plane. `mu_mat4_perspective_zo` stays
as written; the layer applies the flip. Conventional Z remains a pipeline field, not a
global rebuild.

Depth is the other half of the same question: `nilo_toon.slang` takes a
`bool reverse_z` and branches between *"Standard Vulkan [0..1] depth vs reverse-Z
[1..0]"* **[verified]**, so D4 is not purely CPU-side — whichever way it goes, the
shader's `reverse_z` argument and the pipeline's `depth_compare` must come from one
constant, mirrored in one place (per this layer's own contract, rule 9).

## 8. Presentation, and the honest constraint (§1 row 10)

Swapchain-first, with the swapchain as **a first-class target kind**: `target`
wraps "N color views + optional depth", and a swapchain target is one whose views
come from `vkGetSwapchainImagesKHR` and whose `frame_begin` includes acquire and
`present` includes present. Every pass in §4.2 takes a `target`, so offscreen and
on-screen passes are identical.

**Caller surface callback (D2, H18/H25):** the layer still has **no
platform/window code** and no `win.h`/Xlib helper, but there is also no public
`surface` handle. `ctx_desc.create_surface(ctx*, surface_user, &out_surface)`
is invoked once by `ctx_init` **after creating the instance and before selecting
the present queue and physical device**; a false return or null handle fails
init. The resulting caller-owned `VkSurfaceKHR` is stored in
`ctx.instance.surface`; the caller destroys it after `ctx_shutdown`. A null
callback means headless (no present queue, no swapchain target). Surface
extension names (`glfwGetRequiredInstanceExtensions`) go into `ctx_desc` so the
instance enables `VK_KHR_surface` + platform extensions. Rejected: a public
`surface` registry/handle (extra type/ownership and multi-surface ambiguity),
two-phase `ctx_init_device(ctx, surface)` (extra state machine), assuming the
graphics family presents (fails on separate-present devices), and creating the
surface before the instance exists.

**Swapchain lifecycle (D40, H19/H20).** `ctx.swapchain` embeds the primary
swapchain state; `swapchain_target_create` fills it and registers the target.
`target_reattach(t, 0, 0)` on a swapchain target keeps the old target/resources
untouched, marks `cold.suspended = true`, and returns `STATUS_NOT_READY`;
`frame_begin` short-circuits `STATUS_NOT_READY` while suspended without
acquiring/reserving timeline state. A positive extent requeries surface caps,
validates/clamps against min/max/current extent, creates the new swapchain with
`oldSwapchain = old`, then retires the old; offscreen zero extent is
`STATUS_BAD_PARAM`. Initial `swapchain_target_create` requires a usable extent
(0x0/sentinel-with-no-request => `false`, logged). Acquire `SUBOPTIMAL` finishes this frame then sets
`needs_recreate`; `OUT_OF_DATE` does not acquire/submit/present and returns
`STATUS_OUT_OF_DATE`; `TIMEOUT`/`NOT_READY` skip; `SURFACE_LOST` and
`DEVICE_LOST` map to statuses (device lost poisons ctx). Present maps similarly.
Present completion uses `VK_EXT_swapchain_maintenance1` present fences when the
layer requested/selected it, otherwise `vkDeviceWaitIdle` before destroying a
retired swapchain; the frame fence/timeline is never treated as proof present
finished. Rejected: mandatory maintenance1, returning `OUT_OF_DATE` for
minimize (recreate loop), `BAD_PARAM` for minimize, creating 0x0 swapchains,
destroying the old swapchain before the replacement succeeds, or keeping the
old indefinitely without a present completion signal.

**Demo:** `demo_triangle` uses **vendored GLFW source** (`mu_vk/third_party/glfw/`)
outside the layer, sets `GLFW_NO_API`, passes required instance extensions to
`ctx_init`, creates the window surface with `glfwCreateWindowSurface(c.instance.instance, ...)`,
then draws the triangle via the layer. It is compile-verified in this sandbox and
run-verified on a machine with a display/GPU.

**What is verified here [verified]:**
- No GPU: `/dev/dri` does not exist; `nvidia-smi` absent.
- lavapipe works: `llvmpipe (LLVM 19.1.7, 256 bits) api=1.4.305`, `deviceType=4`.
  24 instance extensions. Boot → offscreen render → readback is runnable; a
  presented window is not.
- X11 headers + `xcb` exist; Wayland headers do not; GLFW is not installed
  (hence vendored source for the demo).
- Validation layer `VK_LAYER_KHRONOS_validation` is not installed here; validation
  gating runs on the user machine, sandbox uses lavapipe + assertions.
- **[unchecked]** whether lavapipe accepts a `VK_KHR_swapchain` surface without a
  display; expected not, so window testing is compile-only here.

---

## 9. Error handling and validation (root rule 4, applied)

- **Boot/one-time**: physical-device selection filters candidates by required
  Vulkan 1.3 features, extensions, descriptor-indexing subfeatures and
  descriptor limits/set-layout support **before** accepting a device; if none
  qualifies, `MU_PANIC` names every missing item (feature/extension/limit) and
  the failing `VkResult`/struct. Boot failures are panic (not recoverable).
- **`Status`** (header §3.2): `STATUS_OK`, `STATUS_RING_FULL`,
  `STATUS_OUT_OF_DATE`, `STATUS_SUBOPTIMAL`, `STATUS_SLOT_FULL`,
  `STATUS_NOT_READY`, `STATUS_TIMEOUT`, `STATUS_SURFACE_LOST`,
  `STATUS_DEVICE_LOST`, `STATUS_BAD_PARAM`, `STATUS_BAD_STATE`, `STATUS_ERROR`.
- **Runtime recoverable** (ring full, `OUT_OF_DATE`, slot exhaustion,
  `NOT_READY`/suspended, timeout): return `false` or the explicit `Status`.
  Never assert on driver noise or a normal minimize/surface event. Ring-full
  from transient push APIs is debug `MU_PANIC`, release `false` (D5); staging
  upload exhaustion returns `STATUS_RING_FULL`. Invalid app params are
  `STATUS_BAD_PARAM` (debug assert); invalid call order/handle is
  `STATUS_BAD_STATE` (debug assert).
- **Fatal runtime**: `DEVICE_LOST` poisons `ctx`; subsequent status-returning
  calls except `ctx_shutdown`/`ctx_wait_idle` return `STATUS_DEVICE_LOST`,
  bool-returning calls return `false`, void calls are no-ops. `SURFACE_LOST`
  is returned to the caller to stop presenting and recreate the
  window/surface (shutdown + init in v1). Runtime builds do not panic on
  recoverable/fatal driver results.
- `check(VkResult r, const char *what)` inline, `MU_COLD` on failure branch.
- **Feature verification**: exact mapping in header §3.3; descriptor indexing
  is checked as `descriptorIndexing` plus its required subfeature booleans and
  layout/limit queries, not assumed from API version; EDS2/maintenance5/
  maintenance1 map to extension feature structs. Rejected: select by API/device
  type then discover missing features at pipeline/draw time.
- Debug validation: enable `VK_LAYER_KHRONOS_validation` + `VK_EXT_debug_utils`
  messenger **if the layer is present**; if absent, log once and continue (D29).
  Messages route through `mu_log.h` default logger with a `mu_vk:` prefix.
  Release builds compile the messenger out entirely.
- Zero `VkResult` values cross into the app's hot loop; app sees `bool`/`Status`.
- `ctx_shutdown` is idempotent, checks wait-idle results, drains deferred
  retirement, and debug-asserts live-resource pools are empty (leak gate).
  Destroying an invalid/stale handle is debug assert + no-op in release.

---

## 10. Root AGENTS.md compliance matrix

| Root rule | Concrete consequence in this design |
|---|---|
| 1 layout for the loop | flat arrays indexed by ID; pipeline recipes POD, read once |
| 2 IDs over pointers | `mu_handle_t` for every GPU object; pointer args call-scoped only |
| 3 existence over flags | live resources in handle pools; per-slot bindless dirty tracking is bitsets+counts (O(1)); `mu_sparse_set` only for debug bound-slot validation |
| 4 contracts | §9 |
| 5 control flow | no per-draw switch on resource kind; kind bits used at create only |
| 6 no pointer chasing | bindless = integer index; CPU mirror index-addressed |
| 7 flat 16 B hot rows | draw record packed ≤32 B as specified in header design |
| 8 optional facts = membership | has-depth/has-blend at create; debug bound-slot membership via `mu_sparse_set`; dirty slot membership via bitset bit |
| 9 stream direction | record buffers write-only `MU_RESTRICT`; readback staging read-only after submit |
| 10 honest restrict | vertex/index ring writes and command recording never alias |
| 11 own memory | §5.1 three domains; `mu_scratch` for upload temporaries |
| 12 measure claims | §11 gates; no "faster" without a `mu_bench` number; update API calls and descriptor-write entries counted separately |
| 13 prefer mu | `mu_array`, `mu_span`, `mu_handle_pool`, `mu_bulk_storage`, `mu_id_pool`, `mu_frame_allocator`, `mu_scratch`, `mu_deferred_free` (breaking keyed redesign), `mu_sparse_set` (debug validation), `mu_bench`, `mu_log`, `mu_pcg`; no new container types |
| 14 never apply blindly | bindless crossover measured; desktop bindless vs future mobile bindful kept as separate backends (shared core only); D15 sampler model benchmarked later on RX 9070 XT |
| 15 hot inline, cold outlined | **updated per H12:** public recording calls are ordinary cross-TU `extern "C"` calls (single-header + C++ impl TU); `-flto` optional on bench/release; validation/leak/log paths `MU_COLD MU_NOINLINE`; §11 measures record cost |
| 16 named tunables | `MU_VK_MAX_*`, `MU_VK_MAX_PENDING_UPLOADS`, `MU_VK_PUSH_BYTES`, `MU_VK_RING_*_DEFAULT_BYTES`, `MU_VK_FRAMES_IN_FLIGHT`, `MU_VK_MAX_SWAPCHAIN_IMAGES`, `MU_VK_DELETE_QUEUE_CAPACITY`, `MU_VK_MAX_RETIRE_RECORDS` |
| 17 create vs init | `buffer_create` allocates; `ctx_init` initialises caller stack storage; `ctx_shutdown`/`*_destroy` retire |
| 18 `num_` | `num_colors`, `num_streams`, `num_attrs`, `num_live_resources` |
| 19 param order | `f(ctx, object, params, options, out)`; outputs last |
| 20 struct vs out-ptr | small POD results by value (`target_info`, `Status`); out-ptrs only create family, last |
| 21 `_bytes` | `size_bytes`, `stride_bytes`, `offset_bytes`, ring `*_bytes` |
| §2 build | correctness gate `-std=c99 -O2 -Wall -Wextra -Werror -fno-strict-aliasing`; perf gate `-std=c11 -O3 -DNDEBUG`; `mu_vk.h` declarations compile in C99/C11/C++14. VMA is C++: only in `MU_VK_IMPLEMENTATION` compiled by `mu_vk_impl.cpp`, never in declarations. |
| §2 no globals in frame | no `malloc`/`free` in frame-time path (domain table §5.1) |
| API leakage | layer-owned enums; `Vk*` only in public `ctx` handles and caller-owned `VkSurfaceKHR` (D20) |

---

## 11. Measurement gates (this is how "no overhead" gets paid for)

Using `mu_bench.h`, pinned with `taskset -c 0`, min + median/CV, measured GHz,
non-zero inputs, cold vs warm:

| Gate | Metric | Budget v1 | Why |
|---|---|---|---|
| record cost | CPU µs per 1 000 `draw`s into a recorded CB | ≤ 25 µs | layer's own tax; driver time is the rest |
| bind cost | CPU ns per bindless texture bind | ≤ 5 ns | proves bindless beats set-per-batch at high N |
| bindless crossover | N where bindless beats pool+set-per-batch | measured, reported | rule 14 |
| setup LOC | lines to first visible triangle | ≤ 40 | enemy #1 as a number |
| Vk names | `Vk*` types the app names in descriptors/passes/pipelines | 0 (+ caller `VkSurfaceKHR` at window boundary / callback output only) | API leakage check; header design D20 |
| frame allocs | `vkAllocateMemory` + `malloc` count per frame | 0 | §5.1, debug counter |
| descriptor flush calls | `vkUpdateDescriptorSets` calls per frame at 0 / 10 / 1000 slot changes | 0 calls when nothing changed, else 1 call for dirty slot | proves per-slot bitset batching; no call per entry/kind |
| descriptor writes | unique dirty `VkWriteDescriptorSet` entries per dirty-slot flush at 0 / 10 / 1000 slot changes | equals unique dirty slots, never capacity | batched call overhead is not write count; reported separately |
| state changes | `vkCmd*` state-change calls per draw | ≤ 4 (dynamic uniform offset, vertex buffers, index buffer, push constants) + pipeline bind only on change; binds inside a pass counted | actual "no overhead" claim; revised from old push-constants-only budget |
| bindless RSS | resident CPU mirror + bitsets + update scratch bytes at capacity | reported, mirror ~200 KB + bitsets ~3 KiB + scratch; capacity-dependent | keep validation/update cost visible |
| pipeline create | ms per `vkCreateGraphicsPipelines` via creation feedback (debug) | reported at load | D3 no cache |
| boot RSS | cold first-touch + RSS after boot | reported | both default and tiny-ring test configs |

llvmpipe is a CPU rasterizer: absolute frame times are meaningless for real GPUs;
it validates CPU-side record cost and correctness only. GPU pass time is measured
on the RX 9070 XT.

---

## 12. Correctness gates

- `t_boot.c`: `ctx_init` on lavapipe, print device/features, verify default five
  required features, stored `feature_chain` (incl. optional extensions when
  available), clean shutdown; repeat shutdown to prove idempotence.
- `t_feature_gate.c`: candidate filtering rejects devices missing a required
  feature/extension/subfeature or descriptor limit; failure names the missing
  item; optional maintenance1 absent falls back cleanly; no select-then-fail.
- `t_offscreen.c`: offscreen clear + readback via transfer + map; assert pixel
  values with documented tolerance; golden PNG via `mu_vk/tools/png.c`
  (stored-deflate, no libpng).
- `t_barrier_hazard.c`: explicit `cmd_barrier` Stage/Access transfer/sample or
  compute/storage hazard; layout mirror supplies `oldLayout`; asserts pixels
  and validation-clean transitions.
- `t_upload.c`: `image_upload` region/mip/layer/row-pitch before and inside a
  frame; validates current-frame vs next-frame visibility, staging wrap,
  source memory reusable immediately after return, invalid bounds/usage
  (`BAD_PARAM`), and pending-upload capacity exhaustion (`RING_FULL`).
- `t_bindless_flush.c`: 3 frames in flight; bind/unbind/rebind every frame;
  dirty slot flushes only its own `sets[slot]` after that slot's wait; optional
  `bindless_flush` before first `pass_begin`; zero update calls on clean frame;
  one `vkUpdateDescriptorSets` call per dirty-slot flush carrying all dirty
  kinds; separate call vs write counters.
- `t_leak.c`: churn 10k create/destroy cycles, assert zero leaks and invalidated
  stale handles rejected (debug assert; release no-op); exercises timeline-keyed
  retire queue + record pool.
- `t_delete_queue.c`: growth at `frame_begin`, token stability across record
  reallocation, mid-frame overflow policy (debug panic / release wait+reap),
  dropped/aborted frame still signals reserved timeline value; per-slot waits
  on first and later frames (no underflow).
- `t_frame_abort.c`: `frame_abort` after recording releases acquired semaphore,
  preserves valid layout/present for swapchain, signals timeline, reaps entries;
  offscreen skips present; invalid call order/status poisoning.
- `t_swapchain_policy.c`: headless unit test of acquire/present mapping
  (`OUT_OF_DATE`, `SUBOPTIMAL`, `TIMEOUT`, `NOT_READY`, lost statuses), zero/
  sentinel extent minimize -> suspended/NOT_READY, positive reattach with
  oldSwapchain replacement, optional maintenance1 present-fence/fallback policy,
  offscreen zero extent `BAD_PARAM`.
- `t_record_cost.c` / bench: §11 numbers, including state-change budget,
  descriptor calls/writes, ring record cost.
- Ring overrun test: tiny ring sizes via `ctx_desc` (e.g. 4 KiB) exercise
  debug panic/release false.
- Odd ring-tail test: allocate near end, wrap around, verify slice offsets and
  alignment; tiny `ctx_desc` capacities for bindless/pending-upload growth.
- Validation layer clean on all tests where installed (not this sandbox);
  no validation errors for per-slot updates, barriers, suspended target.
- `headers`: `mu_vk.h` C99/C11/C++14 standalone compile; no Vulkan link;
  runtime `dlopen` loader path.

---

## 13. Findings about the repo this design depends on

1. **[verified] `mu/shaders/` exists (35 Slang modules)** and its README refers to
   `src/vk_v2.h` and `docs/vk-v2-skills-audit.md`, neither of which exists. Pass 2
   **ignores `mu/shaders` entirely**; the layer ships own minimal shaders in
   `mu_vk/shaders/`.
2. **[verified] pass-1 repair artifacts are absent.** `DESIGN.md` pass 1 claimed a
   completed shader repair with `SHADER_FIXES.md` and `mu/shaders/tests/mu_gate.slang`;
   neither file exists in this checkout. That work is not relied on and not redone.
   Recorded user dispositions if `mu/shaders` is revisited later: D12 leave
   `[ForceUnroll]` removed; D13 fix mortar mask behind a named `MU_MORTAR_PEAK`
   constant; D14 keep the duplicate disk bodies.
3. **[verified] `mu_draw2d.h` commits to two-stream IDVS** (`mu_pos2d` 8 B,
   `mu_attr2d` 12 B, 16-bit indices, sizes static-asserted). The pipeline recipe
   supports two streams and `uint16` indices as a first-class case;
   `MU_VK_FEATURE_FULL_DRAW_INDEX32` stays opt-in, not required.
4. **[verified] no Vulkan anywhere in the C tree** — greenfield layer, not a refactor.
5. **[verified] environment:** `gcc`, `clang`, `make`, `cmake`, local `slangc`
   v2026.24.2 present; `libvulkan.so.1` present but no dev symlink; Vulkan headers,
   GLFW, validation layer not installed; X11/xcb headers present; lavapipe ICD works.

---

## 14. What "done" looks like

**Gate now:** `DESIGN.md` pass 4 + `mu_vk/HEADER_DESIGN.md` pass 4 reviewed and
accepted before implementation starts; every decision records rejected
alternatives and why (§15b, header §9). Commit per milestone (D33).

| Milestone | Exit criterion (runnable/checkable) |
|---|---|
| M0 | docs + header design accepted; commit baseline |
| M1 | `mu_vk/` skeleton: vendored deps (Vulkan-Headers/volk/VMA), single-header + `mu_vk_impl.cpp`; `mu_lib` keyed `mu_deferred_free` redesign + tests; `check`, `headers` pass; `t_boot` prints lavapipe device and stored features; feature-gate candidate filtering |
| M2 | offscreen clear + readback; `t_offscreen` asserts pixels; PNG written via `tools/png.c`; barrier arrays + layout mirror; `t_barrier_hazard` |
| M3 | callback surface/no surface handle, target/swapchain lifecycle, suspended minimize/reattach, maintenance1-or-fallback, status mappings; `t_swapchain_policy` headless; GLFW demo target compiles |
| M4 | bindless root sets + per-slot dirty bitsets/batched updates + optional flush; dynamic UBO/vertex/index ring bindings; own `mu_vk/shaders` triangle from SPIR-V bytes; golden pixels; `t_bindless_flush`; `demo_triangle` renders where display exists |
| M5 | `gen_bindings` from SPIR-V + `bindings.h` for `mu_vk/shaders`; `bindings-check` green; N-draw list |
| M6 | `t_record_cost` reports §11 numbers (calls vs writes, state budget, frame allocs); timeline-keyed deferred destroy + retire-record pool + leak gate green; delete-queue growth/overflow, dropped-frame `frame_abort`, ring-overrun and odd-tail tests |
| M7 | `image_upload` region/mip/layer via staging ring; `t_upload`; resize path tested with real/window environment where available; `headers` gate mirrors `check_headers.sh`; final validation pass note |

---

## 15. Decision ledger

**All decisions are resolved (pass 3 architecture + pass 4 audit/header).** No
open design items remain; implementation starts only after explicit acceptance
of the pass-4 docs/header design. Rejected alternatives for every decision are
in §15b and header §9/§9.1.

| Decision | Resolution | Where |
|---|---|---|
| D1 | explicit `final_layout` per attachment; zero = target default; no auto-barrier | §4.2 |
| D2 | caller owns window/surface; `ctx_desc.create_surface` callback after instance returns raw `VkSurfaceKHR`; no public surface handle; no platform code | §8, header §6.3 |
| D3 | no PSO cache; app holds handles; debug assert create outside frame | §4.3 |
| D4 | reverse-Z (clear 0.0, compare GREATER) | §7b |
| D5 | ring overrun: debug `MU_PANIC`, release `false`/degrade | §5.1 |
| D6 | `BGRA8_SRGB` swapchain, LDR present | §8 |
| D7 | `mu_vk/` single-header `mu_vk.h` + `mu_vk_impl.cpp`; Makefile primary, CMake later; `mu.h` never pulls Vulkan | §2 |
| D8 | Y flip owned by viewport (negative height) | §7b |
| D9 | per-usage transient rings: uniform / vertex / staging | §5.1 |
| D10 | scoped constants+layouts mirror from SPIR-V; applies to `mu_vk/shaders`; generated `bindings.h`, diff-checked | §6b |
| D11 | mailbox present with FIFO fallback; frames-in-flight 3 | §5.2, §7 |
| D12 | `[ForceUnroll]` left removed (mu/shaders out of scope) | §13 |
| D13 | mortar mask fix behind named `MU_MORTAR_PEAK` constant (out of scope now) | §13 |
| D14 | keep duplicate disk bodies (out of scope now) | §13 |
| D15 | decoupled image + sampler slots; benchmark `fs_pbr` both ways later on RX 9070 XT | §6 |
| D16 | reflect compiled SPIR-V | §6b |
| D17 | delete `spec_consts`; keep mirror in `bindings.h` | §4.3 |
| D18 | vendor volk + Vulkan-Headers + VMA; runtime dlopen, no loader link | §2 |
| D19 | single transparent stack `ctx`; `ctx_init`/`ctx_shutdown`; no public `device`, no hidden accessors | header §5 |
| D20 | layer-owned enums using `VK_*` values; `Vk*` only in `ctx` handles + caller surface | header §3 |
| D21 | layer location `mu_vk/` | §2 |
| D22 | single-header implementation compiled as C++ TU; cross-TU calls + optional LTO | header §1 |
| D23 | dev toolkit/demo: GLFW vendored for demo | §8 |
| D24 | device pick: discrete preferred, any Vulkan 1.3 fallback incl. lavapipe | §4.1 |
| D25 | default features: 5 required bits; rest opt-in | §4.1 |
| D26 | validation: enable if present, else log and continue | §9 |
| D27 | ring sizing: compile-time defaults (256 KiB / 12 MiB / 24 MiB totals) + `ctx_desc` overrides | §5.1 |
| D28 | bindless capacities: overridable; defaults 4096 / 4096 / 16 | §6 |
| D29 | queue model: graphics+compute + present (after surface callback); dedicated transfer family if present, reserved for future explicit transfers | §7, header §5 |
| D30 | tests: plain C + `tools/png.c`; write golden PNG | §12 |
| D31 | shaders: own minimal in `mu_vk/shaders`; ignore `external/mu_lib/mu/shaders` | §2, §13 |
| D32 | logging: `mu_log.h` logger, layer prefix/verbose off | §9 |
| D33 | git: commit per milestone | §14 |
| D34 | deferred destruction: timeline-keyed `mu_deferred_free` (breaking keyed redesign; `push_after` for CPU use), preallocated retire-record pool + token index (stable across reallocation), grow at `frame_begin`, per-slot timeline waits, `frame_abort` signals reserved value, debug panic / release wait+reap mid-frame | §5.2, header §5.2 |
| D35 | `ctx` layout: nested snake_case state structs, strict 64B hot/cold alignment + static asserts, embedded primary swapchain + target handle | header §5.1 |
| D36 | feature chain stored (`core/v11/v12/v13/maintenance5/eds2`); 5 required defaults; maintenance5/EDS2/BDA/full_draw_index32 opt-in; no pipeline cache/imageless FB | §4.1, header §3.3 |
| D37 | defaults: max 8 swapchain images; 1024 delete entries / 1024 retire records (overridable in `ctx_desc`) | header §2, §5 |
| D38 | descriptor update: per-slot dirty bitsets+counts; flush only `sets[slot]` after its wait; boot scratch; one batched `vkUpdateDescriptorSets` per dirty slot; optional `bindless_flush` before first `pass_begin`; no `UPDATE_AFTER_BIND` | §6, header §6.4 |
| D39 | surface/init: single `ctx_desc.create_surface` callback after instance, before present queue/device selection; null = headless; caller destroys `VkSurfaceKHR` after shutdown; no `surface` handle | §8, header §5/§6.3 |
| D40 | swapchain lifecycle: optional `VK_EXT_swapchain_maintenance1` present fences, else `vkDeviceWaitIdle`; `oldSwapchain` replacement; zero extent suspends target (`NOT_READY`); acquire/present status mapping | §8, header §6.3 |
| D41 | barriers: compact `image_barrier`/`buffer_barrier` arrays + layer Stage/Access flags; layer mirrors current image layout for `oldLayout`; one `vkCmdPipelineBarrier2` per array call | §4.2, header §6.2 |
| D42 | upload: `image_upload` region/mip/layer/offset/extent/pitch descriptor; copy to staging ring immediately; record transfer+barrier in current frame or next `frame_begin`; pending uploads capacity | §5.4, header §6.1 |
| D43 | uniforms/geometry: dynamic uniform ring offset + vertex/index ring binds in `cmd_draw`; per-draw state budget counts all (≤4 + pipeline bind on change) | §7, header §6.7 |
| D44 | statuses/features/lifecycle: full Status set incl. NOT_READY/TIMEOUT/SURFACE_LOST/DEVICE_LOST/BAD_PARAM/BAD_STATE; feature/extension/subfeature/limit filtering at boot with named panic; device-lost poison; `frame_abort`; per-slot waits; token indexes; idempotent shutdown | §9, header §3.3/§6.7 |
| D45 | bindless desktop vs future mobile bindful: separate backends sharing core concepts/skeleton, not root bindless layout in shared APIs | §15b, header §9.1, `docs/bindless-vs-bindful.html` |
| D46 | one root pipeline layout shared by graphics/compute; push-constant range `VK_SHADER_STAGE_ALL`; `vkCmdPushConstants` uses that layout and `VK_SHADER_STAGE_ALL`; same 3 per-frame sets | §15b, header §6.6/§6.7/§9.1 |
| H1–H16 | header design deviations / pass-2–3 revisions (rejected alternatives in header §9) | `mu_vk/HEADER_DESIGN.md` §9 |
| H17–H26 | pass-4 header decisions with rejected alternatives | `mu_vk/HEADER_DESIGN.md` §9.1 |

### 15b. Rejected alternatives and why (all decisions)

Every architectural decision in §15 and header §9 records what was not chosen
and the reason. Interface-level pass-4 alternatives are repeated from
`HEADER_DESIGN.md` §9.1 in condensed form.

| Decision(s) | Rejected alternatives and why rejected |
|---|---|
| D1 | Auto-inserted barriers / render-pass implicit transitions: hidden GPU work and driver guesses; require app `final_layout` explicit. Default layout as `UNDEFINED` for every pass: would silently discard contents where preservation is needed; zero means documented target default only. |
| D2 | Layer-owned platform/window creation: violates no-platform-code and duplicates GLFW/Wayland/X11; caller-supplied surface after device creation: layer cannot select a present-capable queue family/device before device creation; requiring a window: prevents headless contexts. |
| D3 | Built-in pipeline cache: unbounded load-time file/cache ownership and stale cache invalidation; app handles pipelines. Spec-constant placeholder: second source of truth vs generated reflections. |
| D4 / D8 | Right-handed positive-depth near=0 convention: reversed-Z gives better depth precision with zero extra work; flipping Y in projection matrix loses one owner/needs shader convention; layer owns negative viewport height. |
| D5 | Silent clamp/skip on ring exhaustion: hides dropped draws; debug panic catches authoring bugs, release returns failure so caller degrades. Blocking/allocating a new buffer on frame path: stalls/allocates. |
| D6 / D11 | UNORM or HDR swapchain formats: presentation/display compositing not guaranteed and HDR policy undefined; mailbox request without FIFO fallback breaks FIFO-only surfaces; more/fewer frames in flight: 3 is pipeline-depth default, configurable only as named constant. |
| D7 | Split public headers / header-only with Vulkan in every TU / linking loader: breaks single-header and no-Vulkan-leak goals; C++-only implementation keeps VMA/volk out of app compile. |
| D9 | One shared transient arena for all usages: vertex/uniform/staging have different alignment and lifetime/write patterns; separate drops alignment waste. |
| D10 | Hand-written binding mirrors: diverge from SPIR-V; generating from reflected SPIR-V keeps scoped constants/layouts single-source. Reflect only C++ runtime shader: generated header checked at build. |
| D12 / D13 / D14 / D31 | Repairing/relying on `mu/shaders`: unmaintained duplicates and missing referenced files; own minimal `mu_vk/shaders` avoids coupling. Leaving `[ForceUnroll]` removed, mortar fix behind named constant, duplicate disk bodies kept: recorded for later `mu/shaders`, out of scope now. |
| D15 | Coupled image+sampler slots: forces duplicate image descriptors per sampler and forecloses sampler sharing; decoupled wins and crossover is measured later. Bindful-only for desktop: rejected until measured; bindless path selected for desktop. |
| D16 | Runtime shader reflection of raw compiled module each launch: compile-time/offline generation deterministic and no runtime parser. |
| D17 | Public `spec_consts` field: duplicate constant sources and hardwired specialization constants; delete. |
| D18 | Link `-lvulkan` / loader prototypes: tight coupling and link dependency; vendored volk + dlopen works with only `libvulkan.so.1`. |
| D19 | Global/static renderer or hidden `device` accessor: multiple contexts/leak verifiability and root rule 2/ID transparency; single stack `ctx` with public fields and explicit init/shutdown. |
| D20 / D25 | Raw `Vk*` enums/structs in app surface: breaks naming/API leakage gate; layer-owned enums map constants once. Tiny mandatory feature set vs huge required set: five defaults keep portability, opt-in bits for advanced paths. |
| D21 / D22 | Put layer under `external/mu_lib`: modifies dependency tree and mixes layer with library; `mu_vk/` owns layer. Separate C + C++ source modules / compiled `.a`: single-header + one C++ TU simplifies integration; ordinary calls + optional LTO. |
| D23 | System GLFW dependency: not installed in sandbox and version drift; vendored demo-only GLFW outside layer. |
| D24 | First enumerated physical device or hard require discrete: picks lavapipe/weak or fails laptops; prefer discrete then any qualifying Vulkan 1.3 device. |
| D26 | Require validation layer always: absent on many machines/sandbox; enable if present else log, release compiles out. |
| D27 | Fixed ring sizes only or heap-allocate on need: cannot tune tiny/overrun tests and heap on frame path; compile defaults + runtime overrides. |
| D28 | Fixed bindless capacities (no override): tests/small footprints and huge atlases need distinct sizes; defaults 4096/4096/16 with overrides. |
| D29 | Only graphics+present queue: misses async compute/transfer future; dedicated transfer family only if present and reserved for future explicit transfer avoids mandatory cross-family handoffs now. |
| D30 | libpng test dependency: extra external dependency; stored-deflate PNG writer is tiny C and deterministic. |
| D32 | Custom logging/printf: bypasses project logger/routing; use `mu_log.h` with prefix, verbose off. |
| D33 | One large final commit: unreviewable history; commit per testable milestone. |
| D34 | Old frame-bucket `mu_deferred_free` (4 buckets): depth/lifetime not tied to actual timeline and cannot serve arbitrary retire values; keyed FIFO ring supports CPU `push_after` and GPU timeline values. Raw handle pointer as payload: handle slot reused immediately and record array moves on growth; use record token index. Freeing immediately / stalling on destroy: use-after-free or frame stall. `frame - N` arithmetic: underflows early frames; per-slot waits. Panicking on runtime lost in release: app cannot report; poison + status. |
| D35 | Flat giant `ctx` fields/split separate swapchain object: flat struct bloats hot cache lines; nested hot/cold structs keep 64B domains and embedded primary swapchain accessible via target handle. |
| D36 | Assume API 1.3 enables features/extensions: descriptor indexing subfeatures/limits and extension feature structs are opt-in; verify candidate before select and store chain. Pipeline cache / imageless framebuffer: unnecessary for dynamic rendering/no cache. |
| D37 | Heap-sized default delete queue/swapchain images or unlimited growth: fixed defaults bounded memory, overridable for tests; max 8 swapchain images covers common swapchains with static hot arrays. |
| D38 | Global or all-set flush at `frame_begin`: races frames still reading other sets; per-slot `mu_sparse_set`: scattered/larger than bitsets; change-log+cursors: duplicate writes/coalescing and lifetime across slots; `UPDATE_AFTER_BIND`: permits write but does not prevent concurrent GPU read race and adds slow driver path; one update call per entry/kind: host-call overhead; no `bindless_flush`: impossible same-frame visibility safely, so explicit opt-in before first pass. |
| D39 | Public `surface` handle / `surface_create` / `swapchain_desc.surface`: extra registry/type and multi-surface ambiguity; two-phase device init: state machine; assume graphics family presents: fails separate present family; pre-instance surface creation: invalid. |
| D40 | Return `OUT_OF_DATE` or `BAD_PARAM` for minimize: recreate loop or blames normal event; create 0x0 swapchain: invalid; destroy old before replacement succeeds: loses target on failure; mandatory maintenance1: missing extension breaks boot; frame fence as present completion: false WSI lifecycle; retain old forever without present-fence policy: leaks/stale resources. |
| D41 | Old `cmd_barrier_image/buffer` full-flush helpers: no producer/consumer masks and overly conservative; one helper per barrier: API chatter; caller-supplied `oldLayout`: burdens app/tracking errors; always `oldLayout=UNDEFINED`: discards contents; expose `Vk*` barrier structs: API leakage; layer tracks per-image layout to supply old layout safely. |
| D42 | Old full-image mip0/layer0-only upload: insufficient for mips/layers/regions; mip-chain batch now: extra bookkeeping/API; defer source copy until frame: caller must retain source and potentially race; uploads inside frame only: awkward asset path; immediate one-shot transfer submit+wait: frame stall; dedicated transfer queue: extra CB/submission/ownership handoff; not validating `TRANSFER_DST` format: later validation error. |
| D43 | Bindless UBO slot table: enlarges descriptors/write path and still needs dynamic offset; push-constants-only: 128 B too small; one global uniform buffer written by CPU: per-frame slots/updates and cache hazards; hidden bind caching skipping offsets: correctness violations. |
| D44 | Select by API/device type only then fail on missing feature: late failure/half-created device; assume descriptor indexing implies subfeatures/limits: false; missing layout support checks: pipeline failure later; panic on SURFACE_LOST/DEVICE_LOST: unrecoverable hard exit instead of report; unsigned frame subtraction: underflow; raw pointers as tokens: dangle after growth; panic stale handle in release: debug assert+no-op is diagnosable/safe; custom abort leaving semaphore/image/timeline unsignalled: deadlock/leak. |
| D45 | One descriptor abstraction for desktop+mobile in v1: premature abstraction and no mobile target now; hard-code bindless root layout/feature requirements in core: blocks future bindful pool/multi-set design; claim bindless universally faster: driver/TBDR variance, rule 14; keep `UPDATE_AFTER_BIND`: no gain. Header H1–H16 rejected alternatives: see `mu_vk/HEADER_DESIGN.md` §9. |
| D46 | Two domain pipeline layouts (graphics vs compute): Vulkan allows a pipeline layout to include push-constant ranges/stages not used by a particular pipeline; `VK_SHADER_STAGE_ALL` is a valid stage mask and avoids invalidating the layout for one domain. Separate layouts add a second boot handle plus current-layout tracking on push commands without changing descriptor sets or the frame path. Moving compute push constants to UBO/SSBO just to avoid `ALL`: adds descriptor traffic/ring updates and drops cheap push constants. Raw `VkShaderStageFlags` in the public API: leaks Vulkan types and lets callers mismatch the range. Per-pipeline layouts: needless object churn. No "faster" claim is made either way; if profiling later shows driver stage-tracking cost, measure `vkCmdPushConstants` with ALL vs domain-specific layouts before adding split layouts. |
