# PS5: path from ~50 fps to 60 fps

State on 2026-11-21 (R79–R81, uncommitted on top of 535b54f): the tutorial room runs at a steady
50–53 fps, with stretches at 59 and one ~1 s dip to 20–35 fps about once a minute.

The game asks for 60 fps (present interval 1, FIFO), so every frame has to fit in 16.6 ms.

## Where a frame goes now

Totals are per 5 s window at ~50 fps (`Load stats`, `Thread busy`, `Graphics lock waits`).

| Thread | Busy | Role |
|---|---|---|
| t999 replay worker | ~89% (holds the graphics lock 4.4 s / 5 s) | Bottleneck. ~1,800 draws a frame at ~5.8 µs each, plus present. |
| t1 main thread | ~68% | ~1.2 s of that waits on the graphics lock in `nvnQueuePresentTexture` (frame pacing behind the worker). |
| t24 render thread | ~58% | Records the next frame. No longer waits on any lock. |

## 1. Asynchronous present (R81, written and built, NOT yet tested)

- **Problem:** present was fully synchronous. `gpu-present/present.c` waited on a fence for the
  acquire, then submitted the blit and waited for the GPU to finish everything queued before it.
  Every frame, the worker sat out the GPU's whole frame: ~27% of worker samples were RADV
  `queue_wait_seq`/`sleep_us` with clock reads.
- **Change:**
  - `present.c` now keeps three frames in flight: per-frame command buffers, fences, and
    acquire/render semaphores.
  - Acquire signals a semaphore, the blit waits on it and signals the present semaphore, and
    nothing waits on the CPU.
  - `live_present.c` records into the frame's own command buffer.
  - Six Vulkan thunks were added to `ps5/compat/vkloader/vkthunks.c`. That file is generated, so
    regenerate it with `gen.py` later.
- **Risk:** whether binary semaphores work end to end on PS5 RADV and the VideoOut WSI. The WSI
  code says it handles present wait semaphores. If presents fail, the log prints
  "Live PS4 VideoOut present failed". In that case try a fence-only variant: keep the per-frame
  rings but drop the semaphores, relying on single-queue ordering.
- **Expected:** removes most of the worker's GPU waits, likely enough for 60 on its own if the
  GPU isn't the limit.

## 2. Cut the worker's per-draw cost (~5.8 µs/draw → under 4 µs)

`General draw timing` and `prof-host.py --thread t999` show where it goes:

- **Descriptors (~0.75 µs/draw):** cache descriptor sets by content (texture views, samplers,
  uniform ranges) and reuse a set when a draw binds the same resources as an earlier one. Many
  draws share materials.
- **Pipeline lookup (~0.5 µs):** keep the last pipeline key and skip the hash when the state
  matches. Cache the hash per program pair.
- **Record (~0.85 µs):** skip `vkCmdSetViewport`/`vkCmdSetScissor`/`vkCmdBindPipeline`/
  `vkCmdBindVertexBuffers` when unchanged from the previous draw in the batch.
- **Upload (~0.5 µs):** `generic_upload` zeroes and refills a support buffer (73 floats) every
  draw. Build it once, and upload uniforms only when the range or contents changed.
- **Resolve in `run_draw_generic` (~2 µs outside the live draw):**
  - `draw_span` calls `nvn_front_resolve_pool`, which walks every memory pool on every
    uniform, stream and index lookup. Add a sorted pool index or a last-hit cache.
  - `generic_resolve_texture` calls the front per texture per draw; cache it by
    (pool, handle) within a job.
- **Smaller items:**
  - `sync_linear` and `pokopia_vk_texel_refresh` show kernel calls per draw; check how often
    they actually copy.
  - Emulated TLS (`__emutls_get_address`): read the thread-locals once per call into a local
    struct.

## 3. Shorten the main thread's present path

`nvnQueuePresentTexture` still takes the graphics lock and waits ~4.5 ms per frame for the
worker's yield. It only queues worker item 2, so it can run under the recording lock alone,
like FenceSync (it already releases the locks when the worker queue is full).
`nvnWindowAcquireTexture` could go the same way once its window access is checked against
`present_nvn_frame_execute`.

## 4. Fix the periodic ~1 s dip (fps 20–35 once a minute)

Not investigated yet. Capture a profile during a dip (`watch-world.py` shows which window) and
check for shader/pipeline creation, texture creation or texel uploads, cold-texture paging (off
today), or a log flush.

## 5. If the worker is still the limit: two workers

Split the replay so the CPU resolve (front lookups, guest reads, descriptor and pipeline choice)
runs on one thread and Vulkan recording on another, joined by a per-draw packet queue. This is
a bigger change. Do it only if 1–3 fall short.

## 6. Measuring

- **Loop:**
  1. `compile-runtime.sh` and `link-title.sh`
  2. `ps5-ctl.py push`
  3. `play-intro.py` (~5 min)
  4. `watch-world.py --max-s 60`
- **What to read:**
  - The FPS counter, top-right.
  - The `Graphics lock waits by call` line.
  - Per-thread `gfx_wait/rec_wait/gfx_hold` (worker `gfx_hold` should drop below ~3.3 s / 5 s).
  - `General draw timing`.
  - `prof-host.py`.
- **Saves:** they still don't persist, so every run replays the intro. Fixing saves would cut
  each test from ~8 min to ~3.

## What R79–R81 changed (for reference)

- **Recording lock:**
  - `nvnCommandBuffer*` recording, queue submit/fence/flush, `nvnSyncWait`, front getters,
    descriptor registration and window getters take a recording lock instead of the graphics
    lock. The worker takes only the graphics lock.
  - Lock order: graphics → recording → global.
- **Unhandled indirect calls:** calls into SDK-internal NVN/VI code that no adapter handles
  return before taking any lock. 12.8k calls had been waiting 6.7 s per 5 s behind the worker.
- **Guest-heap fast path:** guest heap reads and writes skip the memory query and the global
  lock, unless a stack alias overlaps. This was the hidden cap: worker cache misses waited on
  the global lock.
- **Faster texture front:**
  - Front textures are hashed with O(1) unlink. Registration went from 7 µs to 0.7 µs per call.
  - Textures released during a lock-free call are destroyed at the next locked call.
- **Per-draw replay:** each shader's resource list is parsed once, and the index min/max scan
  is skipped for streams bound in place.

## Outdoors (R89, measured 2026-11-21)

Outdoors in the first village area runs at 40–42 fps. It is CPU-bound, not GPU-bound:

| | Per 5 s window |
|---|---|
| Draws | ~540,000 (~2,650 a frame; indoors ~700) |
| Replay worker (t999) | holds the graphics lock ~4.7 s (94%), ~6.5 µs per draw |
| Render thread (t24) | ~3.6 s busy (72%): it would cap near 57 fps even with a free worker |
| GPU (draw batches, timestamped) | ~1.7–2.0 s busy (35–40%) |
| Present ring waits for the GPU | none |

What R89 changed:

- **Shadow readback** (`live_texture_upload.c`): the game reads 1x1/8x8 textures back about once a
  second outdoors (likely auto-exposure). Each read used to copy and then `vkQueueWaitIdle`
  (~110 ms with the lock held). Now a copy is recorded at the end of the draw batch that wrote the
  texture, and the read waits only for that batch (`readbacks shadow=` in the log).
- **GPU timestamps** around every draw batch (`GPU draw batches= busy_ms=`), and present-ring
  wait time (`Present GPU-behind waits=`).
- A 6-slot batch ring was tried: worker fence waits halved but per-draw cost rose ~15%; reverted
  to 2.
- Nested NVN calls (game memory callbacks) no longer charge the outer call's time to the inner
  call's name in `Graphics stats top`.

To reach 60 outdoors, the worker needs ~4.5 µs per draw or less (section 2, then section 5), and
the render thread's per-call cost has to fall too: `nvnBufferGetAddress` alone is ~4,000 calls a
frame (~2.5 ms), then the bind/draw entry points.

## R90: per-draw cost round (2026-11-21)

Outdoors went from ~41 fps to 47–53 fps. The exact figure depends on the scene, and the scene
changes between boots: draws per frame drift from ~2,580 to ~2,650, probably with the real-time
clock. Compare changes inside one session with `debug/flags` (below), not across boots.

| Change | Effect |
|---|---|
| `prepare_sample` remembers textures prepared this guest submit (`live_texture_upload.c`) | skips ~800k checks / 5 s; small |
| Small uploads (≤512 KiB) on the replay worker go through an 8 MiB host ring, recorded into the open draw batch (no submit, no wait) | removed two GPU drains a frame (the per-frame 2x1 RGBA32F parameter texture); prepare 0.9 s → 0.17 s / 5 s |
| A draw batch holding ≥32 draws is submitted at a guest fence sync (`execute_nvn_sync`) | without it, `nvnSyncWait` included whole batches: 48 vs 40 fps |
| Lock-free NVN calls use the lock-free heap check (`read_guest`/`write_guest`) | `nvnBufferGetAddress` 0.63 → 0.18 µs, ~1M calls / 5 s |
| Recording-only calls skip the global kernel lock (recording lock only) | kernel-lock acquisitions ~3M → ~190k / 5 s; render thread 78% → ~60% busy |
| Redundant pipeline / viewport / scissor / descriptor-set binds skipped | record 0.61 → 0.35 s / 5 s; no fps change (A/B) |

Ring bug found on the way: a ring segment last used by the *open* batch was treated as reusable
after a wrap. During loading, one batch stages more than 8 MiB, so later uploads overwrote copies
that hadn't run yet and some textures were wrong (blue trees, stippled rock). Fixed: any segment
entered anew must belong to a retired batch.

`debug/flags` in the mailbox (decimal; read every 0.5 s) for in-session A/B
(`F:\Pokopia-work\ab.py 0 1 0 1`):

| Bit | Value | Effect |
|---|---|---|
| 0 | 1 | no bind skipping |
| 1 | 2 | no batch submit at fences |
| 2 | 4 | submit at every fence regardless of size (measured 40 fps, worse) |
| 3 | 8 | also submit after each guest job with ≥64 draws (neutral/worse) |

Where it stands at ~48 fps:

- The replay worker is ~78% busy and idles ~0.6 s / 5 s waiting for work.
- The game waits ~0.7 s / 5 s in `nvnSyncWait`.
- The GPU is ~40% busy.
- `vkQueueSubmit` costs ~0.16 ms (1,500 batch submits / 5 s).

The frame is now latency-bound: game records → worker replays (~16 ms) → GPU runs (~8.5 ms) → the
fence the game waits on. More submits make it worse, probably because each submission boundary
drains the GPU.

Next:

1. Cut the worker's replay time further (it is on the latency chain): resolve ~1.8 µs/draw outside
   the general draw, descriptors ~0.75 µs, uniform upload ~0.5 µs, `sync_linear`'s 4 MiB compare a
   frame.
2. Find which sync the game waits on (by call site) and whether it is frame N-1's end. If so,
   submitting just that frame's final batch earlier would help, without splitting every fence.
3. Section 5 (two workers) still applies.

## R94: 60 fps outdoors, standing and turning (2026-11-22)

Test: `F:\Pokopia-work\perf.sh TAG` boots the outdoor save, measures 15 s standing still, then
holds the right stick for 30 s (the camera turns the whole time). Same save, same time of day each
boot.

| Build | Still | Turning (mean / min) |
|---|---|---|
| Codex's uncommitted work + its flags (start) | 59.3 | 56.4 / 54.4 |
| R94 | 59.6–59.7 | 59.7 / 59.6 |

Windows run at 298–299 presents per 5 s (the FPS counter shows 59.6–59.8); the 1–2 missing
frames per window are there standing still too.

What changed:

- **Program lookups:** `nvn_front` kept programs in a list. A program cache miss walked the whole
  list, and the bind-program path on the render thread missed constantly: 14% of its host time
  while turning. Programs are now also in hash buckets (`program_buckets`).
- **Guest heap check:** `guest_heap_plain` scanned every stack alias (up to 128) on each guest
  access the host makes. It now caches 64 KiB blocks known to be alias-free, tagged with an alias
  generation bumped on every snapshot. Render thread 12% → 1.5%; the worker also dropped ~10%.
- **Indirect calls:** every guest indirect call (the game's virtual calls on all threads) went
  through `dispatch_graphics`, which did timing and per-thread bookkeeping (emulated TLS, a TSC
  read, two atomic stores) before checking whether the target was a graphics call at all. The
  address check now comes first. Main thread −10%, render thread −4.5%.
- **Per-call timing:** off by default (debug flags bit 15). `stat_now_ns` no longer calls
  `pthread_once` each read. `STAT_ADD` is a plain load and store instead of a locked add.
- **Default flags:** with no `debug/flags` file the loader uses `POKOPIA_DEBUG_DEFAULTS`
  (`vk_flush.h`): bits 9, 15, 18–22 and 24. Before, the speedups only applied when the file held
  Codex's value (2172387904), and a missing file meant 0.

New debug flags: 15 (no per-call NVN timing), 16 (pause the sampling profiler; measured neutral).

Measured and not kept (A/B while turning, same session):

| Flag / change | Result |
|---|---|
| 25 precise main-thread sleep (spin) | −0.7 fps |
| 26 pin main, render and worker threads | −0.7 fps |
| 27 direct uniforms, 29 interned dispatch, 30 alias bins | neutral to −0.5 fps |
| 2 submit at every fence | +0.3, noise |
| Main-thread 1 ms polls shortened to 0.25 ms | −0.3 fps |
| Profiler paused (16) | neutral |

How a frame goes now (frame trace, `debug/flags` bit 28): the main thread's loop waits until the
frame is due (1 ms sleeps), signals the render thread, which records ~9–10 ms of NVN calls and
submits; the main thread then presents. The render thread is ~50% busy and the worker ~64%, so
the frame is the chain, not one saturated thread.

Still open:

- **Late-session drift:** the game's job threads (t4–t8) get busier the longer a session runs (t4
  +50 ms per 5 s window early on); most of it is guest math under `f_710190b640`'s callers, so
  game-side work. Earlier builds dropped from 59 to 49 fps by in-game sunset; not retested on R94
  past ~10 minutes.
- **Render thread recording** is still ~4.5 ms of host time a frame (indexed draws ~535 ns each,
  ~2,400 a frame). Shaving it is the main remaining margin.

## R95: black clouds fixed (2026-11-22)

The sky's cloud layer (vertex bf3452f82f8c5f7b, fragment 8010f4846df5fa37, a 2048x256 band
drawn large around the camera) wrote NaN into the HDR target (R11G11B10); the tonemap showed it
black and bloom spread a white halo. Found by skipping draws by shader hash at runtime
(`debug/skip` in the mailbox holds one hash; empty or absent skips nothing).

Fix (`vk_program.c`, `spirv_patch`): when that shader's module is created, scalar multiplies and
FMAs follow the GPU's zero-times-anything rule, and its colour outputs turn NaN into 0 and clamp
to the largest finite R11G11B10 value. Every module also gets `InverseSqrt(max(x, 1e-30))`.
The log line `NVN SPIR-V patched key=...` confirms it. Frame rate unchanged (59.6 still, 59.7
turning).

Ruled out on the way: zero-filling textures sampled before anything wrote them (the bloom chain
was the first suspect), and the 51 cloud-puff billboards (096c2fdc7931ecad), which only looked
guilty because a dump of the HDR target after them already held the NaN.

## R96: 120 Hz output and the game's own frame limiter (2026-11-22)

- **120 Hz:** PS5_Vulkan offers only FIFO, but switches VideoOut to 119.88 Hz when the title's
  `param.json` declares high frame rate (`attribute3` 0x80040 = 524352) and the display runs at
  120 Hz; otherwise it measures the vblank and stays at 59.94 Hz. The surface takes the first
  display mode, which is then the 120 Hz one.
- **The 60 fps cap is the game's:** a faster guest clock (`debug/tickscale` 150) raised 59.7 fps to
  79.7. The limiter (main module `0x710089df20`) targets `60.0f / f_710013fc00()` (which returns
  1.0), sleeps 200 us steps until `elapsed >= freq / target`, then derives the frame's delta time
  from the measured ticks. `ps5/build/patch-lift.py` replaces the 60.0f at `0x710089e1d4` with
  `pokopia_frame_limit_bits()` (30, 60, or 1000 for Uncapped) at build time.
- **Uncapped speeds parts of the game up:** with the limiter lifted it ran ~97 fps standing and
  ~70 turning, but some systems step per frame assuming 60, so play runs fast above 60. The menu
  keeps the option; 60 is the default.
- **Above 60 the chain is work-bound:** main-thread update (~10 ms, including waiting for the replay
  worker's previous frame) then render-thread recording (~6.6 ms), mostly serial; turning, the
  replay worker reaches ~78% busy.
- **Game code at -O2:** `compile-game.sh` now defaults to `-O2` (`GAME_OPT`, `GAME_OBJ_TAG` override
  the level and keep objects apart).
- Debug mailbox additions: `framecap` (30/60/0), `tickscale` (percent), `tickcallers` (1 counts
  system-tick reads by caller, 2 logs them), `memfind`/`memread` (guest memory search and dump).

## R97: where a busy frame goes, and the overlap plan (2026-12-07)

Measured on a launch-class PS5 in the busy village area at 1080p, standing still (~50 fps, ~20 ms a frame), with
the frame trace (debug flags bit 28), wait sites (bit 6) and the sampling profiler switched on mid-session.

**The frame is two steps in series:**

1. The game's render thread (t24) records the frame: ~11.4 ms. It hands everything over only at the end
   (`nvnQueueSubmitCommands`).
2. Our replay worker (t0/t999) turns the frame's big list into Vulkan: ~8.4 ms for ~2,700 draws (~3.1 µs each).
   The GPU runs alongside as batches go out; its tail after the worker is ~0.8 ms.
3. The main thread (t1) polls the frame's fence (~11 polls a frame, 1 ms sleeps between) and lets the render thread
   start the next frame a median 0.78 ms after the worker finishes that job (138 of 138 traced frames).

So the frame is record + replay (~20 ms). Overlapping them would make it the longer of the two (~12 ms).

**Measured and not enough on their own** (live A/B, same spot):

| Change | Result |
|---|---|
| Interned dispatch (bit 29) | 49.6 → 49.8, 50.5 → 50.5 |
| In-place uniforms (bit 27 then) | 50.2 → 50.8, 50.3 → 50.1 |
| In-place uniforms + texel buffers (1.3.1 default; bits 17/23 copy) | 51.8 → 52.3, 51.4 → 51.8 |
| Graphics mode: tell the game it is handheld | ~55 both ways (GPU lighter, same draws) |

**Worker profile** (top level, busy spot): `run_draw_generic` 12.7% self; texel buffer copies 10.7% (now in place);
the driver's clock reads 7.5% (`os_time_get_nano`: `clock_gettime` costs 878 ns on this PS5, rdtsc 11 ns); uniform
copies 5.6% (now in place); pipeline lookup 5.3%; `sync_linear` 3.8%.

**Render thread** (our NVN layer's share): strcmp name chains in `nvn_replay_dispatch_keyed` 14.6%, calls into
system libraries from `call_indirect` 15.5%, emulated TLS (`__emutls_get_address`) 11.5%. Real, but small next to
the serial replay.

### Early replay (the overlap)

There is no mid-recording point today: a list is one Begin/EndRecording pair and its operation stream grows with
`realloc`. The plan:

1. **Publish a prefix** every N draws (say 256) and at EndRecording: a chunked operation stream (fixed blocks, no
   realloc) with `(count, used)` published with release semantics, only after the operation's charge succeeded
   (`append_metered` can roll the last one back).
2. **Speculative replay** on the worker, under `gfx_lock`, only while its queue is empty (the common case while
   the render thread records): replay the published prefix into a separate `VkCommandBuffer` and arena slice, with
   `bound.valid=false` and rendering ended at each segment's end. Stop at anything with side effects or order
   dependence: `OP_COPY*`, `OP_TIMESTAMP`, `OP_SYNC`, compute with copy-back storage, draws that need
   `prepare_sample` uploads or a `sync_linear` compare.
3. **At submit**, keep it only if: the list's first submit since seal, the list is next in the job, and a global
   "Vulkan state generation" (bumped by every executed job, present, copy and texture upload) is unchanged. Then
   insert the prebuilt command buffers in order and replay the rest normally. Otherwise discard it (reset the
   command buffer, free the arena slice) and replay as today. Submit validation should skip the validated prefix.
4. Lists submitted twice replay normally; lists never submitted free their speculative work at eviction.

Prerequisite done in 1.3.1: texel buffers and uniforms are read in place at GPU time, so a draw replayed before
submit cannot capture stale data the game writes after recording it.
