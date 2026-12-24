<style>
  :root { --bg:#f6f7f9; --card:#fff; --ink:#1b1f24; --muted:#57606a; --line:#d0d7de; --accent:#0969da; --bad:#cf222e; --warn:#9a6700; --ok:#1a7f37; --code:#f0f3f6; }
  * { box-sizing: border-box; }
  body { margin:0; max-width:none; padding:0 0 80px; background:var(--bg); color:var(--ink); font:16px/1.6 -apple-system,BlinkMacSystemFont,"Segoe UI",Helvetica,Arial,sans-serif; }
  main, body > h1, body > h2, body > h3, body > p, body > ul, body > ol, body > table, body > pre, body > blockquote, body > hr { max-width: 1040px; margin-left:auto; margin-right:auto; padding-left:24px; padding-right:24px; }
  body > h1 { margin-top:36px; font-size:2rem; line-height:1.2; }
  body > h2 { margin-top:44px; padding-bottom:8px; border-bottom:2px solid var(--line); font-size:1.45rem; }
  body > h3 { margin-top:30px; font-size:1.12rem; }
  pre { background:var(--code); border:1px solid var(--line); border-radius:10px; padding:18px 20px; overflow-x:auto; font:13px/1.45 ui-monospace,SFMono-Regular,Menlo,Consolas,monospace; }
  code { background:var(--code); border-radius:4px; padding:1px 5px; font:0.9em ui-monospace,SFMono-Regular,Menlo,Consolas,monospace; }
  pre code { background:none; padding:0; }
  table { border-collapse:collapse; margin-top:12px; margin-bottom:18px; background:var(--card); border-radius:10px; overflow:hidden; display:table; width:calc(100% - 48px); }
  th, td { border:1px solid var(--line); padding:9px 12px; vertical-align:top; text-align:left; }
  th { background:#eef2f6; }
  blockquote { border-left:4px solid var(--accent); background:#fff; margin-top:14px; margin-bottom:14px; padding-top:8px; padding-bottom:8px; border-radius:0 8px 8px 0; color:var(--muted); }
</style>

# Bindless descriptor updates, frame slots, and bindful vs bindless

Notes for `mu_vk` (desktop, bindless) and the future mobile renderer (bindful).
Companion to `skill-audit.md` finding F1.

---

## 1. Why "write all 3 sets at frame_begin" is wrong

Three CPU frame slots reuse one descriptor set each:

```text
  CPU records frame N into slot (N % 3)
  GPU may still be executing frames N-1 and N-2 in the other two slots
```

Bad timeline (pass-3 design, rejected in pass 4):

```text
time ─────────────────────────────────────────────────────────────►

GPU:  [ frame 0: reads set 0 ][ frame 1: reads set 1 ][ frame 2: reads set 2 ]
                                      ▲                    ▲
CPU:  wait slot 0 done                │                    │
      frame 3 begins                  │                    │
      apply dirty -> write set 0      │                    │
                  -> write set 1 ─────┘ RACE               │
                  -> write set 2 ──────────────────────────┘ RACE

      frame 4 begins (slot 1) ...
```

`vkUpdateDescriptorSets` is a host write to descriptor memory the GPU is
reading. Waiting for slot 0 only proves slot 0 is free. Slots 1 and 2 may still
be reading their sets. `UPDATE_AFTER_BIND` removes the "cannot write a bound
set" API rule, but it does **not** create a data race exemption: the host still
must not overwrite descriptors the GPU is actively using.

The same problem exists for **slot reuse**: if an image slot is freed and reused
while an old pending set still points at it, the old frame resolves the new
image. `mu_vk` already ties slot reuse to the retire clock; that is separate
from updating the descriptor sets.

---

## 2. Correct model: each set is updated only after its own slot is free

```text
time ─────────────────────────────────────────────────────────────►

GPU:  [ frame 0: reads set 0 ][ frame 1: reads set 1 ][ frame 2: reads set 2 ]
             done                    done                  done
CPU:                               wait slot 0
                                   frame 3 begins (slot 0)
                                   write dirty entries into set 0 only
                                   submit frame 3 -> set 0 becomes busy again

                                   wait slot 1
                                   frame 4 begins (slot 1)
                                   write dirty entries into set 1 only
```

Selected data needed (pass 4):

```text
bindless_state
  per-slot dirty bitsets     dirty_image_bits[3], dirty_buffer_bits[3],
                             dirty_sampler_bits[3] + counts per kind
  boot update scratch        VkWriteDescriptorSet + image/buffer/sampler info
                             sized to effective ctx_desc capacities

frame_begin(slot):
  wait previous frame in `slot` completed     (its timeline value, if any)
  if count[kind][slot] > 0: scan its bitset, build all writes in scratch
  apply only dirty entries for `slot` to sets[slot] in ONE vkUpdateDescriptorSets
  clear only dirty[slot] counts/bitsets
  record frame using sets[slot]
```

Rejected here: a global dirty set (clearing after slot 0 drops changes for
slots 1/2); per-slot `mu_sparse_set` (large scattered arrays vs 64-word
bitsets); change log + per-slot cursors (duplicate writes need coalescing and
log lifetime spans all slots); one update call per entry/kind (same writes,
more host calls).

Why per-slot dirty state instead of one global dirty set:

```text
global dirty set + clear after slot 0 flush:
  bind A -> global dirty {A}
  slot 0 flushes A, clears global dirty
  slots 1 and 2 never receive A  ✗ (their sets still hold the placeholder)

per-slot dirty sets:
  bind A -> insert A into dirty[0], dirty[1], dirty[2]
  slot 0 flushes and clears dirty[0]
  slot 1 later flushes A from dirty[1]
  slot 2 later flushes A from dirty[2]        ✓
```

A small change log with a per-slot cursor is equivalent: each slot consumes
entries after its own cursor. Either way the invariant is:

> A descriptor set is written at `frame_begin(slot)` only after the previous
> submission that used it has completed, and never while it is pending.

### Same-frame semantics

If typed `image_unbind`/`image_bind` (or buffer/sampler equivalents) happens
**during recording**, the current frame's set has already been flushed. That
change becomes visible at the next `frame_begin` for that slot, not mid-frame.
For explicit same-frame visibility, call `bindless_flush(ctx)` only before the
first `pass_begin`; it flushes only the current slot's set with the same one-
call path and clears only that slot's bits. This contract is stated in
`HEADER_DESIGN.md` §6.4. Rejected: always allowing mid-frame update (unsafe
after bind/pending use) and a separate descriptor set/pool per frame (extra
layout/pool complexity for same visibility).

### `UPDATE_AFTER_BIND`, reconsidered

It remains unnecessary for `mu_vk` if we keep 3 sets and update only the freed
slot. Keeping it off removes required flags on pool/layout/bindings and avoids
driver paths for after-bind updates. The cost is 3 root sets, but bindless
binding happens once per pass, not per draw.

---

## 3. Bindless vs bindful: the real difference

### 3.1 Bindless (desktop `mu_vk`)

```text
one big descriptor table per frame slot

  images[0] images[1] images[2] ... images[4095]
  buffers[0] ... buffers[4095]
  samplers[0] ... samplers[15]
        │
        └─ one root set, same layout in all 3 slots

draw call:
  bind pipeline
  push constants { material_id, image_slot, ... }
  draw
  (descriptor set already bound once per pass)
```

- Shader indexes the table dynamically: `images[slot]`.
- Needs descriptor indexing (non-uniform indexing, array features, limits).
- Updates touch a shared table; therefore must be copied per frame slot and
  written only when that slot is free (or synchronized another way).
- CPU cost: O(1) slot allocation, one set bind per pass, push constants plus
  dynamic UBO/vertex/index binds per draw (≤4 state changes + pipeline bind on
  change).
- Memory: resident mirror of all slots; placeholders make unbound reads
  visible.
- Driver/hardware risk: wide arrays can have different performance across GPUs;
  requires exact feature/limit validation.

### 3.2 Bindful (future mobile renderer)

```text
descriptor pool per frame slot (3 pools)

  slot 0 pool: [ set(material A) ][ set(material B) ] ... reset after fence
  slot 1 pool: [ set(...) ] ...                         reset after fence
  slot 2 pool: [ set(...) ] ...                         reset after fence

draw/material batch:
  bind pipeline
  bind descriptor set for material A (at set 0, or set 2 after a common frame set)
  push constants { transform, parameters }
  draw
```

- Each draw/batch binds its own small set; no dynamic array indexing needed.
- Sets are allocated from the *current slot's* pool while recording, submitted,
  and recycled only after that slot's fence/timeline wait. The pool itself
  enforces the "don't touch a live frame's descriptors" rule.
- Does not need `descriptorIndexing` / non-uniform indexing / large bindless
  arrays; works on a lower feature floor.
- CPU cost: one or more `vkCmdBindDescriptorSets` per draw or batch, plus push
  constants and pool reset; still no allocation in the steady-state frame path.
- Mobile angle: TBDR hardware and low-end drivers often favor small per-draw
  sets, push constants and material sorting; large bindless arrays are not
  guaranteed to be cheap. Bindful is a deliberate second renderer, not a
  downgrade of the same API.

### 3.3 Shared skeleton and backend boundary

```text
                    +--------------------------------------+
                    | shared renderer core                 |
                    | instance/device/queues/WSI           |
                    | frame slots + fences/timelines       |
                    | targets/passes (dynamic rendering)   |
                    | barriers, rings, staging             |
                    | deferred destruction / retire clock  |
                    +------------------+-------------------+
                                       |
                  +--------------------+--------------------+
                  |                                         |
        bindless backend (mu_vk desktop)       bindful backend (mobile)
        - root set per frame slot              - descriptor pool per frame slot
        - slot tables + dirty tracking         - per-draw/batch set allocation
        - descriptor indexing features         - core descriptor sets
        - push slot ids                        - push per-draw params
        - 0 binds per draw after pass bind     - binds counted per draw/batch
```

Keep bindless assumptions out of the shared core:

1. `pass_begin` should not own "bind root set" in the shared contract; that is
   a bindless hook. Bindful binds sets in `cmd_draw` / material batch.
2. `MU_VK_FEATURE_DESCRIPTOR_INDEXING`, bindless capacities, placeholder
   textures, `image_bind` and typed `image_unbind`/`buffer_unbind`/
   `sampler_unbind` are bindless-backend details.
3. `pipeline_create` layout differs: one root layout shared by graphics/compute with `VK_SHADER_STAGE_ALL` push constants vs multiple set layouts per material/pass. Keep a backend hook for layout creation
   instead of hard-coding one bindless layout in the common pipeline code.
4. Shared per-slot fence/timeline wait is the safe point for both: bindless
   updates its set there; bindful resets/reuses its pool there.
5. Record-cost budgets are separate: bindless measures slot-change flush and
   binds-per-pass; bindful measures binds-per-draw/batch and material-sort
   effectiveness. Do not compare one budget against both backends.
6. Tests split: bindless needs `t_bindless_flush` and feature/limit checks;
   bindful needs pool-reset-after-fence and multi-set material tests.

---

## 4. Selected F1 choice for `mu_vk` (accepted pass 4)

**Per-slot dirty bitsets with dirty counts, update only `sets[frame_slot]`
after that slot's timeline wait.** Add an optional `bindless_flush()` allowed
only before the first `pass_begin` of a frame so binds made while recording can
be made visible in the current frame; without it they take effect at the next
`frame_begin` for that slot. Keep `UPDATE_AFTER_BIND` off. Add:
- per-slot dirty bitsets (or change log + cursor) instead of one global set;
- exact descriptor-indexing subfeature and limit checks;
- explicit next-frame visibility rule for bind/unbind during recording;
- `t_bindless_flush` with 3 frames in flight and changes every frame.

The bindful renderer is kept as a separate backend sharing the core concepts
above; do not bake bindless root-set binding or descriptor-indexing feature
requirements into shared frame/command/pass APIs.

---

## 5. Which update path is fastest on desktop?

Ranked by what costs time on the frame path, not by code appearance:

### 5.1 Per-change CPU cost

| Mechanism | Work per bind/unbind | Memory touched |
|---|---|---|
| Global change log + per-slot cursors | append one `uint32_t` entry | one contiguous log tail (best write locality) |
| Per-slot dirty bitset | set one bit in that kind’s bitset for each of the 3 frame slots + count | 3 cache lines per distinct kind (counts fixed, tiny); boot-allocated |
| Per-slot `mu_sparse_set` | `contains` + write dense/sparse in each of 3 sets | 3 sparse arrays + 3 dense arrays (worst locality; ~hundreds of KiB) |

### 5.2 Per-frame flush cost

| Mechanism | Work at `frame_begin(slot)` when clean | Work when dirty |
|---|---|---|
| Per-slot dirty bitset | 1 branch on a count per kind; 0 scan if count is 0 | scan at most 64 `uint64_t` words per kind (512 B), then one descriptor write per **unique** slot |
| Per-slot sparse set | check count | iterate dense array only; unique slots; better when capacity is huge or slots are sparse |
| Change log + cursor | compare tail index with cursor | walk every log entry since cursor; repeated changes to the same slot cost again unless coalesced with a stamp array |

The expensive operation is **not** the CPU bit test; it is
`vkUpdateDescriptorSets` (driver descriptor-write work). Therefore the best
path is the one that (a) emits each changed slot once per set per frame and
(b) keeps the zero-change frame nearly free. Both bitsets and per-slot sparse
sets do (a); bitsets do it with fixed bounded memory and better cache
locality for the 4096-slot default. A change log needs extra coalescing to
avoid duplicate writes, plus an unbounded-ish ring sized for changes across
all in-flight frames.

### 5.3 Same-frame visibility

`bindless_flush()` before the first `pass_begin` costs exactly the same as the
next frame's auto-flush, only when the caller invokes it. If unused, the frame
does one clean-check branch and pays nothing. It therefore wins on latency
with equal throughput.

### Selected desktop path

1. Per-slot dirty bitsets + counts (allocated at boot, zero frame-path
   allocation); set bit in all 3 slots on change.
2. At `frame_begin(slot)`: after waiting that slot's previous submission,
   automatically flush `sets[slot]` if dirty.
3. Optional `bindless_flush(ctx)` allowed only before the frame's first
   `pass_begin`; flushes `sets[slot]` and clears that slot's bits.
4. Never write another slot's set; never call `UPDATE_AFTER_BIND`.
5. Batch **all** dirty image, buffer and sampler entries for the slot into
   **one** `vkUpdateDescriptorSets` call; a clean frame makes zero descriptor
   calls. Never issue one Vulkan call per dirty entry or per slot kind.
6. Batching reduces API-call overhead only; it does not reduce the number of
   `VkWriteDescriptorSet` entries the driver processes. Count both:
   - `update_calls`: 0 on a clean frame, 1 for any dirty flush of the slot;
   - `descriptor_writes`: number of unique dirty slots written in that call.
   Contiguous dirty runs may be coalesced into multi-element writes later;
   measure before adding that complexity.
7. Build the write list in a boot-allocated scratch array in `bindless_state`
   sized to the effective capacities (the `ctx_desc` slot counts; default
   images 4096 + buffers 4096 + samplers 16), with matching image/buffer/sampler
   info arrays, so the flush never allocates and never needs a second API call
   because scratch ran out.

Steady-state desktop cost: zero descriptor writes and zero
`vkUpdateDescriptorSets` calls on frames with no slot change; one call with
only the unique changed slots on a dirty flush.
