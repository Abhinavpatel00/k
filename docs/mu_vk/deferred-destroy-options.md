<style>
  :root { --bg:#f6f7f9; --card:#fff; --ink:#1b1f24; --muted:#57606a; --line:#d0d7de; --accent:#0969da; --ok:#1a7f37; --warn:#9a6700; --bad:#cf222e; --code:#f0f3f6; }
  * { box-sizing: border-box; }
  body { margin:0; max-width:none; padding:0 0 80px; background:var(--bg); color:var(--ink); font:16px/1.6 -apple-system,BlinkMacSystemFont,"Segoe UI",Helvetica,Arial,sans-serif; }
  main, body > h1, body > h2, body > h3, body > p, body > ul, body > ol, body > table, body > pre, body > blockquote, body > hr { max-width: 1040px; margin-left:auto; margin-right:auto; padding-left:24px; padding-right:24px; }
  body > h1 { margin-top:36px; font-size:2rem; line-height:1.2; }
  body > h2 { margin-top:44px; padding-bottom:8px; border-bottom:2px solid var(--line); font-size:1.45rem; }
  body > h3 { margin-top:30px; font-size:1.12rem; }
  body > p, body > ul, body > ol { padding-top:0; padding-bottom:0; }
  pre { background:var(--code); border:1px solid var(--line); border-radius:10px; padding:18px 20px; overflow-x:auto; font:13px/1.45 ui-monospace,SFMono-Regular,Menlo,Consolas,monospace; }
  code { background:var(--code); border-radius:4px; padding:1px 5px; font:0.9em ui-monospace,SFMono-Regular,Menlo,Consolas,monospace; }
  pre code { background:none; padding:0; }
  table { border-collapse:collapse; margin-top:12px; margin-bottom:18px; background:var(--card); border-radius:10px; overflow:hidden; display:table; width:calc(100% - 48px); }
  th, td { border:1px solid var(--line); padding:9px 12px; vertical-align:top; text-align:left; }
  th { background:#eef2f6; }
  blockquote { border-left:4px solid var(--accent); background:#fff; margin-top:16px; margin-bottom:16px; padding-top:10px; padding-bottom:10px; border-radius:0 8px 8px 0; color:var(--muted); }
  h1 + p, h2 + p { margin-top:10px; }
  hr { border:0; border-top:1px solid var(--line); margin-top:28px; margin-bottom:28px; }
</style>

# Deferred destruction in `mu_vk`

**What we need, every option explained, and how payload lifetime works**

Status: design discussion for the single-header `mu_vk` layer, 2026-12-23. This document does not
change the implementation yet. It explains choices so the header design can be decided.

---

## 1. The problem in one sentence

`buffer_destroy()` must make the handle **invalid immediately**, while the actual `VkBuffer` /
`VmaAllocation` must stay alive until the GPU submission that might still read it has completed.

Two different lifetimes are involved:

```
   app handle (mu_handle_pool slot)             Vulkan / VMA object
   ─────────────────────────────────             ────────────────────
   valid  ─────► destroy() ─────► stale          valid ────────────────────────► reap()
                                       ▲                                         ▲
                              generation bumps                           timeline says
                              right now; old handle                    the last submission
                              fails validation                         using it is complete
```

If we free the Vulkan object at `destroy()` time, the GPU can read freed memory.
If we keep the handle valid until the GPU is done, the app can accidentally use a destroyed handle.
So the handle dies immediately and the Vulkan object moves to a **retirement queue**.

The layer already uses one timeline semaphore. A frame reserves a timeline value at `frame_begin()`
and the submission signals it. The natural retirement key is that 64-bit timeline value.

Requirements for the retirement mechanism:

1. **Correct**: never free before the last submission referencing the object has completed, even if
   the GPU lags several frames behind the CPU, or there are several submits per frame.
2. **No frame-path allocation**: no `malloc` / `vkAllocateMemory` while recording frames.
3. **Bounded, predictable memory**: fixed defaults with named constants; growth only at safe points.
4. **Immediate handle invalidation**: stale handles fail `valid()` right after destroy.
5. **Reusable as a `mu` container**: prefer the repo's `mu` library over a new private container.
6. **Overflow policy**: debug catches it; release has a defined recovery.

The last point is where payload ownership becomes tricky: a queue entry cannot point to the handle
slot, because the slot is reused right after `destroy()`.

---

## 2. The clock: timeline values vs. frame buckets

### 2.1 Timeline-keyed retirement (what the previous renderer sketched)

```
CPU                                                                  GPU timeline semaphore
────────────────────────────────────────────────────────────────     ───────────────────────
frame_begin(): reserve value 42                                      completed = 41
  destroy(A) → push { retire_value = 42, payload = A }
  destroy(B) → push { retire_value = 42, payload = B }
frame_submit(): vkQueueSubmit ..., signal timeline = 42

frame_end(): read completed_value (41)
  reap entries with retire_value <= 41      → none

[GPU finishes submission 42, semaphore now 42]
next tick(): completed_value = 42
  reap entries with retire_value <= 42      → destroy A, destroy B
```

Outside a frame, `destroy()` uses the last submitted value (for example 41, already complete or soon
complete). During recording it uses the current frame's reserved value (42).

```
 timeline:   ... ─── 40 ─── 41 ─── 42 ─── 43 ───►
                          ▲      ▲      ▲
                    completed    |      |
                                 |      └─ entries pushed while recording frame 43
                                 └──────── entries pushed during frame 42
                                         (freed only after 42 completes)
```

Properties:

- Precise: one submission completing frees exactly its entries.
- Safe under arbitrary GPU lag: the key only passes `completed_value` when that submission really
  finished.
- Works with multiple submits per frame if each submit has a timeline value (the frame can also use
  one value for the whole frame, which is slightly more conservative but simpler).
- A dropped/aborted frame must still advance the timeline (signal the reserved value with an empty
  submit or an equivalent), or entries tagged to that value must be retagged. Otherwise they never
  reap.
- Destruction keys are non-decreasing in normal operation: frame 42 entries (42), then outside-frame
  entries after submit (42), then frame 43 entries (43). That makes a simple FIFO ring possible.

### 2.2 Frame-bucket retirement (`mu_deferred_free` today)

```
 frames = 4, capacity = N

 cursor
   │
   ▼
 [ bucket 0 ][ bucket 1 ][ bucket 2 ][ bucket 3 ]
     newest     ...          ...        oldest → freed on advance
```

`push(ptr)` appends to the current bucket. Each `advance()` moves `cursor` and frees the bucket that
becomes current, so an entry pushed on frame 0 is freed after four advances (frame 4 boundary).

```
 frame:      0        1        2        3        4        5
 push A      │        │        │        │        │        │
 advance              │        │        │        │        │
 free A                                         ▲
                                         A freed here, regardless of
                                         whether the GPU is actually done
```

- Correct only if the CPU is guaranteed that the GPU is done with anything older than four frames
  (i.e. frame-slot reuse waits on a fence/timeline).
- Coarse: A is held for four frame advances even if the GPU is idle.
- A second submit, async compute, or a slow frame does not map cleanly to buckets.
- No per-submission key; timeline precision is lost.

### 2.3 What the timeline semaphore already costs

The layer already has one timeline semaphore for frame pacing and for reusing frame slots. Reading
`completed_value` once per frame is one `vkGetSemaphoreCounterValue` call and one 64-bit compare per
queue entry. No extra synchronization object is required.

---

## 3. What `mu_deferred_free` looks like today

`external/mu_lib/mu/mu_deferred_free.h` is a header-only, ~190-line container:

```c
typedef struct mu_deferred_free {
    void**             buckets;   /* frames * capacity pointers */
    uint32_t*          counts;    /* one count per frame */
    uint32_t           frames;
    uint32_t           capacity;  /* per bucket */
    uint32_t           cursor;
    mu_deferred_free_fn free_fn;
    void*              user;
} mu_deferred_free;
```

API: `init(frames, capacity, free_fn, user)`, `push(void*)`, `advance()`, `drain()`, `destroy()`,
`pending()`.

Limitations for our use:

| Limitation | Consequence |
|---|---|
| Clock is CPU frame count | Cannot free by timeline completion value |
| `push` stores only `void*` | Needs an external payload-ownership scheme |
| Capacity fixed at `init` | Full bucket returns `false` permanently; no grow/reserve |
| `frames × capacity` table | A keyed timeline queue wants one circular array instead |
| `you can only push to current bucket` | No way to tag an entry with an arbitrary completion key |

Only `test.c` and docs use it in this repo (checked with grep), so a redesign touches few call sites
inside `external/mu_lib`.

---

## 4. Option A — extend `mu_deferred_free` additively

Keep the existing frame-bucket mode working; add a keyed mode to the same struct.

```c
typedef struct mu_deferred_free_entry {
    uint64_t retire_value;
    void*    ptr;
} mu_deferred_free_entry;

typedef struct mu_deferred_free {
    /* existing fields (used in frame mode) */
    void**             buckets;
    uint32_t*          counts;
    uint32_t           frames;
    uint32_t           capacity;
    uint32_t           cursor;
    mu_deferred_free_fn free_fn;
    void*              user;

    /* new keyed-mode fields (inert in frame mode) */
    mu_deferred_free_entry* entries;
    uint32_t                keyed_head;
    uint32_t                keyed_tail;
    uint32_t                keyed_count;
    uint32_t                keyed_capacity;
    bool                    keyed_mode;
} mu_deferred_free;

bool     mu_deferred_free_init_keyed(mu_deferred_free* q, uint32_t capacity,
                                     mu_deferred_free_fn fn, void* user);
bool     mu_deferred_free_push_keyed(mu_deferred_free* q, uint64_t retire_value, void* ptr);
uint32_t mu_deferred_free_reap(mu_deferred_free* q, uint64_t completed_value);
bool     mu_deferred_free_reserve(mu_deferred_free* q, uint32_t capacity);
```

Keyed-mode layout:

```
 entries: [ {key,ptr} {key,ptr} {key,ptr} {key,ptr} {key,ptr} {key,ptr} ]
                ▲                              ▲
              head                           tail        (circular)
              reaped prefix <= completed_value

 old frame-bucket mode stays as-is when initialized with mu_deferred_free_init()
```

- `push_keyed` requires non-decreasing keys (debug assert); O(1).
- `reap(completed)` pops from head while `key <= completed`, O(reaped), amortized O(1).
- `reserve(new_capacity)` reallocates preserving entries. Call only at a safe point (frame boundary).
- `drain()` and `destroy()` must work in both modes.
- Existing users keep calling `init/push/advance`; no call-site changes.

**Pros**

- One container type; rule 13 ("prefer `mu`") satisfied without adding a second deferred-free type.
- Existing tests keep working unchanged.
- Keyed operations are simple; memory per entry is 16 bytes.

**Cons**

- Struct becomes larger and dual-mode; every function must check or dispatch on mode.
- Frame-mode fields are dead weight in a timeline-only application.
- `push_keyed` can't handle decreasing keys without a more complex structure (heap/sorted insert);
  our key discipline avoids that, but the API precondition must be documented and asserted.
- Still an ABI break for anything compiled against the old struct; header-only sources recompile.
- Editing `external/mu_lib` modifies a submodule dependency; its tests should gain keyed cases.

---

## 5. Option B — add a new `mu_retire_queue` container in `mu_lib`

Leave `mu_deferred_free` exactly as it is. Add a purpose-built keyed FIFO:

```c
typedef struct mu_retire_queue {
    struct { uint64_t retire_value; void* ptr; }* entries;
    uint32_t head, tail, count, capacity;
    mu_deferred_free_fn free_fn;  /* or its own callback typedef */
    void* user;
} mu_retire_queue;

bool     mu_retire_queue_init(mu_retire_queue* q, uint32_t capacity,
                              mu_deferred_free_fn fn, void* user);
bool     mu_retire_queue_push(mu_retire_queue* q, uint64_t retire_value, void* ptr);
uint32_t mu_retire_queue_reap(mu_retire_queue* q, uint64_t completed_value);
bool     mu_retire_queue_reserve(mu_retire_queue* q, uint32_t capacity);
uint32_t mu_retire_queue_pending(const mu_retire_queue* q);
void     mu_retire_queue_drain(mu_retire_queue* q);
void     mu_retire_queue_destroy(mu_retire_queue* q);
```

```
 mu_retire_queue (single-purpose, one mode)

   entries ──► [ {key,ptr} {key,ptr} {key,ptr} {key,ptr} {key,ptr} ]
                     ▲                         ▲
                   head                      tail

   mu_deferred_free (unchanged frame buckets) ──► existing users unaffected
```

**Pros**

- Cleanest struct and code; no dual-mode branches or dead fields; smallest per-push cost.
- Existing `mu_deferred_free` users and tests untouched.
- The name says exactly what it does.

**Cons**

- Two similar delayed-free concepts in `mu_lib`.
- Layer's container list grows by one (but it is still a `mu` container, not a layer-invented one).
- Requires editing the `external/mu_lib` submodule and adding tests.

---

## 6. Option C — layer-local queue (no `mu_lib` changes)

Implement a small timeline ring inside `mu_vk.h`, using `mu_bulk_storage` / `mu_array` or a fixed
buffer owned by `ctx`.

```
 external/mu_lib/mu/mu_deferred_free.h        unchanged
 mu_vk/mu_vk.h
   └─ struct retire_queue { ... }            reimplemented in the layer
```

**Pros**

- `mu_lib` stays untouched; no submodule commit/version change; layer is self-contained.
- Can be shaped exactly around `ctx`'s frame lifecycle with no generality.

**Cons**

- Duplicates a deferred-free container inside the layer; contradicts root rule 13's "prefer `mu`".
- Any other project using `mu_vk` gets a second private copy of the concept.
- More code for the layer to own and test.

---

## 7. Option D — only add growth to `mu_deferred_free`, keep frame buckets

Add `mu_deferred_free_reserve(q, new_capacity)` (and maybe per-bucket stats), but keep the
frame-count clock. The layer advances buckets when the reused frame slot's timeline/fence completes.

```
 frame slot 0: wait timeline 39 done → advance bucket → free entries from frame 39
 frame slot 1: wait timeline 40 done → ...
```

**Pros**

- Smallest `mu_lib` change; existing behavior preserved.
- Safe if every frame slot wait bounds GPU lag; no keyed-mode complexity.

**Cons**

- Frees whole frames, not individual submits; async compute / multiple submits per frame are still
  over-retained (or unsafe if you advance by frame count without waits).
- The previous renderer's per-submission `retire_value` capability is lost.
- Frame-bucket `reserve` must preserve per-bucket contents while reallocating; easy but more index
  math than a single circular array.

---

## 8. Side-by-side comparison

| Criterion | A: extend `mu_deferred_free` | B: new `mu_retire_queue` | C: layer-local | D: growth only |
|---|---|---|---|---|
| Timeline precision | yes | yes | yes | no (frame granularity) |
| Multi-submit / dropped frame | yes | yes | yes | tricky |
| GPU-lag safety | automatic | automatic | automatic | relies on frame-slot waits |
| Frame-path allocation | none | none | none | none |
| `mu_lib` edit required | yes (additive) | yes (new file/header) | no | yes (small) |
| Existing `mu_deferred_free` callers | unchanged | unchanged | unchanged | unchanged |
| New `mu` container type | no | yes | no (private) | no |
| Struct/code simplicity | medium (dual mode) | high | high | high |
| Rule 13 fit | good | good | weak | good |
| Payload handling | external token | external token | external token | external token |

**Compatibility answer already given:** if we extend `mu_deferred_free`, you chose a **breaking
redesign** of it rather than a dual-mode struct. That removes Option A as drawn above and turns it
into:

- replace the frame-bucket layout with a single keyed ring API,
- update the few `mu_lib` call sites/tests,
- no old `mu_deferred_free_init/push/advance` behavior promised.

In that world the real choice is between **breaking `mu_deferred_free` into a keyed queue (A′)** and
**leaving it alone + adding `mu_retire_queue` (B)**, with C and D as no-edit alternatives.

---

## 9. Payload ownership: where the Vulkan handles live

This is independent of which queue wins. The queue stores only an opaque `void*` (or token), but the
callback must know which **Vulkan objects** to destroy. The handle slot cannot be that payload:

```
 BEFORE destroy:
   handle pool slot 7  ──► { VkBuffer buf=0xAAA, VmaAllocation alloc=0xBBB }
   app holds handle h = (index 7, gen 3)

 buffer_destroy(ctx, h):
   1. mu_handle_pool_free() → slot 7 is now free, gen bumps to 4
      - app's h=(7,3) is immediately invalid ✔
      - a new buffer_create() can immediately reuse slot 7, overwriting buf/alloc ✘
   2. push retirement entry for the OLD 0xAAA/0xBBB
```

If the queue entry's `user` pointer was `&pool.slots[7]`, the slot might already belong to a new
buffer when the callback runs. If the callback is called with the new buffer's handles, it destroys
the wrong object or double-frees.

### 9.1 Preallocated retire-record pool + token

```
 ctx
  ├─ delete_queue: [ {key=42, token=11} {key=43, token=12} ... ]
  │
  └─ retire_records[capacity]:
        token 11: { kind=BUFFER, VkBuffer=0xAAA, VmaAllocation=0xBBB }
        token 12: { kind=IMAGE,  VkImage =0xCCC, VmaAllocation=0xDDD }

 buffer_destroy(h):
    record = retire_record_alloc()     // O(1) free-list pop, preallocated
    record = { BUFFER, slot.buf, slot.alloc }
    queue.push(retire_value, token(record))
    mu_handle_pool_free(h)             // slot reusable now

 reap when completed >= 42:
    callback(ctx, token 11) → vmaDestroyBuffer(ctx->vma, 0xAAA, 0xBBB)
    retire_record_free(token 11)       // returns to free-list
```

- Zero per-destroy allocation: both arrays are allocated at `ctx_init` and grown only at
  `frame_begin` (same growth policy as the queue).
- Generic callback API stays `fn(void* ptr, void* user)` if `ptr` is the encoded token or record
  pointer; the callback knows `ctx` through `user`.
- Can hold any object kind in a tagged struct/union, or simply be a fixed byte block per record.
- Cost at defaults: 1024 queue entries × 16 B (key+ptr) = 16 KiB; 1024 retire records × ~40–48 B
  ≈ 40–48 KiB; free-list head array optional (can use index links inside records) ≈ few KiB.
  Total on the order of **64 KiB resident** for the default 1024 capacity — trivial and visible in
  RSS stats.
- Needs a policy for record-pool exhaustion identical to queue overflow (debug panic, release wait +
  reap oldest).

### 9.2 Inline fixed-size payload in the queue entry

```
 delete_queue entry (one struct, no separate pool):
   { uint64_t retire_value; uint8_t kind; uint8_t pad[7];
     union { struct { VkBuffer b; VmaAllocation a; } buffer;
             struct { VkImage i; VmaAllocation a; } image;
             ... } payload; }
```

- **Pro:** one allocation, no token/pool indirection; no second capacity to size; no record
  exhaustion case.
- **Con:** the queue becomes Vulkan-aware (or has a fixed max payload size and a generic byte
  buffer); every entry pays the largest payload size (e.g. 40+ bytes) even for tiny objects; less
  generic for arbitrary callbacks; if a new resource needs more payload bytes than the union,
  changing the entry size changes all entries.
- Could be generalized as `{ uint64 key; uint32 size; uint8 bytes[N]; }` plus a callback that
  decodes it; still caps payload at `N`.
- With a callback function pointer per entry (`fn + user` + payload), each entry grows to ~64+ bytes,
  so 1024 entries ≈ 64 KiB — similar total to 9.1 but paid for every slot whether used or not.

### 9.3 Heap allocation per destroy (closure)

```
 destroy() → p = malloc(sizeof(Record)); *p = ...; push(key, p);
 callback(p) → destroy GPU object; free(p);
```

- **Pro:** simplest generic API; grows automatically; arbitrary payload size/type.
- **Con:** a heap allocation on every destroy, which may happen while recording a frame. This
  violates the layer's no-frame-allocation gate, adds allocator contention, and creates an OOM path
  inside `destroy()` (which returns `void`). Acceptable only if destroy is documented/asserted as a
  cold, asset-load-only operation — which is not true for churn tests or streaming.

---

## 10. Payload options comparison

| | 9.1 Pool + token | 9.2 Inline union | 9.3 malloc closure |
|---|---|---|---|
| Frame-path allocation | none | none | **yes** |
| Memory at 1024 capacity | ~60–70 KiB total | ~40–64 KiB | variable + heap overhead |
| Generic payload kinds | any record layout | fixed union / byte cap | any |
| Second capacity to manage | yes (record pool, same growth as queue) | no | no |
| Per-destroy CPU cost | free-list pop + queue push | memcpy into entry + push | malloc + init + push |
| Complexity in public header | token index, record pool | union kinds, max payload size | none |
| Fits zero-alloc / RSS gates | yes | yes | no |

**9.1** is the safe general choice; **9.2** is the leanest if we accept the queue knowing a small
closed set of GPU object kinds (which is true for this layer: buffer, image, pipeline, sampler, …).
Both fit the no-allocation rule. **9.3** fails it.

Whichever is chosen, the following are already agreed and independent of the option:

- Default delete capacity / retire records: **1024** (swapchain images default 8).
- Growth only at **`frame_begin`**: grow to `max(current, previous_peak * 2)`.
- Mid-frame overflow: debug `MU_PANIC`; release **waits and reaps** oldest completed entries to make
  room, then grows at the next frame boundary.
- Destroy clock: during recording → current frame's **reserved** timeline value; outside a frame →
  **last submitted** timeline value; at shutdown → `ctx_wait_idle` + drain all.

---

## 11. Use cases visualized

### 11.1 CPU/game frame delay — the old `mu_deferred_free` use case

```
 CPU frame clock (completed_frame = 9)
 destroy(mesh) on frame 9, wants "free after 3 ticks"

   push_after(q, completed_now = 9, delay = 3, ptr)
        key = 9 + 3 = 12

 frame:       9        10        11        12        13
 completed:   9        10        11        12
 push        ▲
 reap                                     ▲  key 12 <= 12 → free mesh
```

Useful for ECS/component teardown, worker-job safe points, hot-reload snapshots, audio
callbacks — any system whose progress is a frame/tick counter and has no GPU timeline.
Note: `mu_lib` has tests for this container but **no production caller** in this repo.

### 11.2 GPU timeline — the `mu_vk` use case

```
 frame_begin reserves timeline value 42 (GPU may still be at 39)
 destroy(tex) during recording → key 42
 frame_submit signals timeline 42

 GPU completed timeline:   39      40      41      42
 push                                     ▲
 reap: no         no      no      no      ▲ 42 <= 42 → free tex
```

Handles multi-submit, async compute, dedicated transfer queue, GPU lagging behind CPU.
Frame-count buckets cannot express this without assuming a frame-slot wait.

### 11.3 Job-system / counter — any monotonic completion counter

```
 jobs: 116 117 118 119 120
 target for this group = 120
 destroy(obj) → key 120
 workers complete until completed_jobs = 120
 reap(completed_jobs) → free obj at 120
```

### 11.4 One keyed container covers all of them

```
                mu_deferred_free (single keyed circular queue)

  ctx / caller
      │
      │  push(retire_key, ptr)        or   push_after(cur, delay, ptr)  [inline helper]
      ▼
  entries: [ {key=42, ptr} {key=42, ptr} {key=43, ptr} {key=45, ptr} ]
                 ▲                                            ▲
                head                                         tail
      │
      │  reap(completed_value): pop head while head.key <= completed_value
      ▼
  callback(ptr, user) for each popped entry

  GPU path:  push(frame.timeline_value, ptr)     reap(completed_timeline_value)
  CPU path:  push_after(q, frame_counter, 3, ptr) reap(frame_counter)
  job path:  push(completed_jobs_target, ptr)     reap(completed_jobs)
```

`push_after(cur, delay, ptr)` is literally `push(q, cur + delay, ptr)`. Frame delay is a special
case of keyed retirement, not a separate data structure.

### 11.5 One container vs. two containers

```
 ONE (recommended)                          TWO
 ─────────────────                          ───
 mu_lib/mu/mu_deferred_free.h               mu_deferred_free  (frame buckets)   ← CPU users
   • keyed ring                             mu_retire_queue  (keyed ring)      ← mu_vk
   • push / push_after / reap / reserve       duplicate: init, drain, destroy, callback,
   • used by CPU frame users via push_after   reserve, overflow handling, tests
   • used by mu_vk via push
                                            two concepts with overlapping semantics
```

### 11.6 Payload ownership (decided: preallocated record pool + token)

```
 ctx
  ├─ delete queue:  [ {key=42, token=11} {key=42, token=12} ]
  └─ retire_records[1024] (preallocated at ctx_init; grown only at frame_begin):
        11: { kind=BUFFER, VkBuffer=0xAAA, VmaAllocation=0xBBB }
        12: { kind=IMAGE,  VkImage =0xCCC, VmaAllocation=0xDDD }

 buffer_destroy(h):
    record = retire_pool_alloc()               // free-list pop, no malloc
    *record = { BUFFER, slot.buf, slot.alloc }
    queue.push(key, token(record))
    mu_handle_pool_free(h)                     // handle invalid immediately

 reap when completed >= 42:
    callback(ctx, token 11) → vmaDestroyBuffer(...); retire_pool_free(11)
```

Default capacity 1024; queue entries ~16 B each, retire records ~40–48 B each; total ≈60–70 KiB,
resident from boot. Mid-frame overflow: debug `MU_PANIC`; release waits/reaps oldest completed
entries; next `frame_begin` grows capacity to `max(current, previous_peak * 2)`.

---

## 12. What is still open

1. **Container shape:**
   - **A)** One container: breaking redesign of `mu_deferred_free` into the keyed ring + inline
     `push_after(cur, delay, ptr)` helper; delete old bucket mode; update `mu_lib` tests/docs.
   - **B)** Keep `mu_deferred_free` untouched; add `mu_retire_queue` in `mu_lib` for keyed use.
   - **C)** Layer-local keyed queue in `mu_vk.h` (no `mu_lib` edit).
   - **D)** Keep frame buckets only (no keyed queue; rely on frame-slot waits).
2. **If A is chosen:** keep the existing name `mu_deferred_free` for the keyed queue (with the
   helper), or rename the type (e.g. `mu_retire_queue`) and drop the old name.

**Already decided:** payload storage = preallocated retire-record pool + token (11.6); delete
capacity / retire records default 1024; growth only at `frame_begin`; mid-frame overflow waits and
reaps in release; destroy uses reserved frame timeline value during recording and last submitted
value outside a frame.

---

## 13. Decision recorded (2026-12-23)

- **Container:** one keyed `mu_deferred_free` in `mu_lib` — breaking redesign into a
  single `{retire_value, ptr}` FIFO ring with `push`, `reap`, `reserve`, `drain`,
  and inline `push_after(cur, delay, ptr)`; old frame-bucket API removed, tests/docs
  updated. No second `mu_retire_queue` type.
- **Payload:** preallocated retire-record pool + token in `ctx.deletes`.
- **Capacity:** defaults 1024 queue entries + 1024 retire records, overridable in
  `ctx_desc`; growth only at `frame_begin` (`max(current, previous_peak * 2)`).
- **Overflow:** debug `MU_PANIC`; release waits/reaps oldest completed entries,
  grows next `frame_begin`.
- **Clock:** reserved frame timeline value during recording; last submitted value
  outside a frame; shutdown waits idle + drains.
