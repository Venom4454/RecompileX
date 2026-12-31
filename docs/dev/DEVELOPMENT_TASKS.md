# Development tasks

## PRAGMATA recorder pressure follow-up (2026-12-30)

- Completed a narrow fix so repeated `Recorder::Keep(resource, bytes)` calls in one open batch reuse the existing owner retention and byte accounting. No byte budgets, in-flight lifetime rules, synchronization, upload operations or shader inputs changed.
- There are 34 byte-bearing `Recorder::Keep` call expressions across the recorder, texture, depth, guest-buffer and multisample paths. Several sit on texture upload/write-back and depth staging flows, while some allocate per-operation buffers; the recorder also reuses upload scratch. This makes repeated accounting possible, but the physical e4 log predates the aggregate repeated-owner counter and cannot establish runtime frequency by callsite. Its 3,022 upload-limit submissions/3,017 waits fall to 90/108 in a later interval while batching still reaches 505.5 per frame. Do not attribute the whole regression to this path.
- The e4 trace records 61,000 resource builds and cumulative image/descriptor preparation of 86.8/12.4 seconds, plus a 13.56 ms average draw commit and 10.18 ms average wait for queue room. These figures identify resource preparation and serialization as measured work, not redundant work: the trace does not expose cache-hit/miss or repeated-owner incidence per callsite. Do not make a policy change or speed claim from these counters alone.
- The existing replay tools need `calls.bin` and `memory.bin`. Physical capture is not currently supported by the iOS path: `FrameRecorder::committedRanges()` throws outside Windows/Linux. No matching PRAGMATA capture is present in mounted artifacts. A host capture of the same heavy scene can support a repeatable replay comparison without another player build; otherwise a player-side capture implementation and player build would be required. Replay throughput on lavapipe is not iPhone/MoltenVK FPS.
- The deterministic recorder pressure harness compares `e4d0deeb` with the candidate: 2,640 versus 4 submissions and 2,640 versus 4 fence waits, with median 1.972 ms versus 0.304 ms in the final candidate run. It models a shared kept owner under the batch cap; it is not a representative PRAGMATA render workload and is not evidence of an FPS gain. Do not claim an end-to-end speedup from it.
- Candidate kept-byte and viewport/culling Vulkan tests pass with lavapipe and validation layer 1.4.335. Apple Clang compiles modified `Recorder.cpp` for arm64 iOS 18.0 against the installed iPhoneOS 27.3 SDK. No full player build was run.
- Next meaningful benchmark requires a matching heavy-scene host capture or a supported capture source. The current physical player cannot create the replay input, and the attached log does not identify which `Keep` callsites account for limit submissions. Keep memory limits unchanged; first obtain representative workload evidence.
- Continue the inverted-scene investigation separately with a short `APS5_DUMP_DRAW_SLOT1` capture using the exact slot-1 address, and compare the effective viewport, target extent, scissor, front face and cull mode. The capture changes reuse/async behavior, so do not use it for performance comparison. No global flip or cache-invalidating shader change is authorized by current evidence.

## Graphics-first PRAGMATA follow-up (2026-12-30)

- A new physical title-screen comparison shows inverted 3D content with upright UI. The current source already contains upstream PR #23165's programmed-viewport fix and PR #20827's initial-register behavior, including at `e26a5074`. Do not apply another global Y flip or change front-face handling from the screenshot alone.
- The source maps negative AGC Y scale to negative `VkViewport::height`; shader position exports, fragment coordinates and the final presentation sampling have no unconditional Y flip. Vulkan defines front-face winding in framebuffer coordinates, so a culling mismatch remains possible only if AGC and Vulkan use different facing conventions. The physical selection has no draw register values or culling counters, and the screenshot has no exact timestamp match to the log.
- Added `InitialContextTests` coverage for AGC Y-scale sign, cull-bit combinations and both front-face settings. `LinearTargetScissorRows` reads back a triangle with positive and negative Vulkan viewport heights and checks row reversal plus front/back culling. Restored the persistent ARM64/Rosetta Lima VM at the requested 4-vCPU, 6-GiB, 80-GiB sparse-disk settings, reusing the existing SDK and source checkouts. Baseline passed 9/9 tests; the focused candidate suite now passes 11/11 with validation 1.4.335. The multi-extent fixtures require copied storage, verify zero-filled inaccessible holes and committed-only writeback, then check subsequent reuse and topology changes. The original gap fixture left the alleged hole mapped; it now protects that range and confirms it remains untouched. Both Vulkan logs show layer insertion and zero VUIDs. Lavapipe does not establish Apple direct-BDA or MoltenVK correctness.
- The e26 player IPA contains MoltenVK 1.4.3. Its dylib matches the retained cache artifact after the package script changes the install name; the e26 build recipe pins MoltenVK source revision `b93bdef3e3a218a2a670c9a25f65682967ebdc85`. That exact source passes negative viewport height directly to Metal viewport conversion and maps front-face winding to the matching Metal enum; neither path changes the supplied sign.
- `APS5_DUMP_DRAW_SLOT1` filters by the exact hexadecimal slot-1 address and writes registers to `draw_slot1.regs`; request dumps are deduplicated by shader address but can include large captured memory regions. It requires `APS5_PROFILE_DRAW=1`, overwrites the register file on later matches, and disables draw-entry reuse and async handoff. Use a short state-capture run, separate from performance measurements; avoid per-draw `APS5_TRACE_DRAWS` for this check.
- The supplied late physical window has 2,294 draw commits, 1,218 dispatch commits, 6.681 seconds of draw-path mutex holds, 658 locked GPU waits totaling 751 ms, and 260.7 recorded batches per presented frame, alongside 3.04 seconds of reported idle gaps per frame. This is evidence of command-processing and synchronization pressure, not proof that the viewport inversion causes the slowdown. The provided sample has no cutscene interval. Startup pipeline replay is about 2.46 seconds and does not explain later frame throughput. Keep graphics and memory findings separate until a matched physical run identifies a causal path.
- `[gpu-costs]` confirms command-isolated GPU profiling ran in the physical trace. It can distort that sampled window, so command isolation now requires `APS5_PROFILE_GPU_COSTS=1`; leave it off for frame-rate measurements. The new default-off and opt-in checks are registered as host-only tests. `APS5_PROFILE_DRAW` remains available for draw, dispatch, submission and lock timing.
- Treat the physical comparison with `e26a5074` as a reported regression signal, not a controlled attribution: that player reached gameplay with about 3 GiB available; later memory-policy changes regressed FPS and stability.
- The candidate selectively restores the prior sparse-upload comparison, import-budget and working-set reserve defaults while keeping aggregate Vulkan budget accounting and bounded pressure eviction. Sparse copied-upload comparison remains opt-in as it was at `e26a5074`; working-set reserve is capped at 768 MiB and at one eighth of smaller limits. Focused working-set host tests pass, and all six modified translation units compile for arm64 iOS with the installed SDK.
- Baseline and candidate focused Vulkan regressions have run in the restored guest; candidate now passes 11/11, including `agc_driver_graphics`, viewport orientation, front/back culling and profiling gates. The final log is `../RecompileX-linux-env/validation-runs/candidate-sparse-copied-storage-vulkan.log`; it shows Khronos layer insertion and no `VUID-` diagnostics. Keep `APS5_PROFILE_GPU_COSTS` unset for performance measurements; the explicit enabled test is only an opt-in gate check. StopReport remains enabled. Lavapipe does not validate Apple direct-BDA or MoltenVK behavior.
- Apple Clang 21 previously compiled the modified production `Recorder.cpp` and `GuestBufferMemory.cpp` for arm64 iOS 18.0 using the installed iPhoneOS 27.3 SDK and existing player flags. This sparse regression correction changes tests only; no production translation unit changed in this pass. No player build was started.
- Upstream barrier narrowing (#29410) remains a high-value candidate after Vulkan validation is available. Tessellation capture reuse (#26691) needs physical evidence that PRAGMATA exercises that path. Do not adopt the broad #28411 series or Linux-centric #28808 as a stack. Keep #30815 deferred because its shader-cache format change invalidates existing caches.
- The focused regressions pass. Next performance evidence must come from a matched physical comparison against the reported better-performing `e26a5074` player, with StopReport enabled and intrusive GPU cost sampling left off. Compare translation, submission and waits, render passes, texture churn, gameplay and cutscene presentation. Do not make a frame-rate claim from lavapipe or source review.

## Apple iOS Recorder diagnostic correction

- Resolved the stage-5 Apple Clang failure by making `reportKeptBytes` use the same `std::size_t` type as the
  in-flight byte counter. Its `%zu` size fields and explicitly cast `%llu` event fields now match their
  arguments.
- The exact existing player compile recipe compiled `Recorder.cpp` with Apple Clang 21.0.0, arm64, the
  iPhoneOS 27.3 SDK and iOS 18.0 deployment target. Output was written under `/private/tmp`; existing player
  outputs and ccache remain intact. No full player build was started.
- Linux validation missed the error because the x86-64 Linux typedefs for `std::size_t` and `std::uint64_t`
  coincide. The remaining recent budget and telemetry format sites were reviewed for Apple type compatibility.

## Physical PRAGMATA OOM follow-up (2026-12-30)

The bullets below describe the policy before the graphics-first rollback recorded above. The import-budget and working-set defaults in that earlier response are superseded; the telemetry gaps and physical risks remain open.

- The supplied physical trace reached 39.9 FPS, then failed with `VK_ERROR_OUT_OF_DEVICE_MEMORY` at 7,763/8,192 MiB. The working-set report counted 92 reclamation attempts, 18 without enough room. StopReport v23 is working.
- The report lists about 4,222 MiB of guest imports, 1,143 MiB sampled textures, 771 MiB active general buffers, 555 MiB storage textures, and 1,713 MiB of copied draw inputs released during reclamation. The full log is not in the mounted checkout, so allocation owners and live/retired/pinned import totals remain unknown.
- `APS5_GPU_WORKING_SET_MIB` is supplied through the process environment; the physical log does not identify the launcher that set it. It now caps, but cannot raise, a nonzero aggregate Vulkan budget; it is a fallback only when Vulkan reports no device-local budget. The separate device-free reserve remains, with no second subtraction of process-memory reserve in the working-set path.
- The default import budget follows a lower host-heap report before allocation failure. Explicit `APS5_HOST_IMPORT_MIB`, existing imports and synchronization are preserved. The physical report's 4.125 GiB available import budget now constrains new default imports earlier than the prior 6 GiB setting.
- Recorder submissions and waits remain governed by existing byte limits. New opt-in profiling prints effective per-batch/in-flight caps and peak bytes. The 1,888 submissions and 3,426 waits cannot justify raising caps without that live-byte evidence.
- Pressure cleanup evicts oldest unpinned sparse uploads only up to the requested cache bytes and leaves normal idle-age rounds unchanged. Buffer-pool relief counts only bytes it actually returns. The supplied excerpt has no `[sparse-refresh]` samples; `APS5_TRACE_BIGBUF` already reports tracked, compared and copied bytes per sparse refresh. Retain that safety check and measure it on the next run.
- The helper overlap scan found no exported-function conflicts. The broad branch scan was inconclusive for stale PRs that conflict with `main`; direct review of #4448, #5372, #6197 and #7642 found distinct idle-import lifetime, joined/spanning-import and descriptor-ring batching proposals. Do not adopt #4448's idle retirement until import pinning and physical idle-byte evidence justify that separate watch/lifetime change.
- The same safe suite passed 9/9 on baseline and candidate under lavapipe with Khronos validation 1.4.335. Candidate import budget/lifetime cases passed before the broader graphics test hit the same unavailable sparse-heap fixture as baseline. `/dev/udmabuf` and Apple direct-BDA behavior remain untested in Lima; do not describe lavapipe results as Apple validation. See log paths in `DEVELOPMENT_STATUS.md`.
- Next physical evidence should identify active general-buffer owners, import live/retired/pinned bytes, sparse comparison cost, texture churn, submission pressure and device-loss behavior. Keep StopReport enabled and maintain the 30 FPS target before pursuing 45–60 FPS.
- No player build, shader-cache change, CI workflow, remote build, release, game upload, deletion or change to existing game data occurred.

## Original Mac player manifest retry

- The run at `4a9238cfbb7866b8f4445f79857fe01a6ec79316` built and NID-patched all 414 libraries, with zero failed dependencies. The final manifest stage rejected `3rdparty/SDL2` because `git diff-index` treated a ctime-only change to `src/audio/coreaudio/SDL_coreaudio.m` as tracked source modification even though the file contents match the pinned commit.
- `validate_checkout` now compares tracked content with `git diff --quiet` in the root and initialized submodules. A regression fixture verifies metadata-only changes pass and actual content changes still fail.
- The failed run's compiled libraries and persistent compiler cache remain in place. Retry uses the same build tree incrementally, then reruns manifest generation and packaging. Do not start the player build until the user authorizes it.

## Copied sparse topology transition and ccache check (2026-12-29)

- The sparse test now draws from the page that becomes committed after the copied multi-extent case. It expects
  `Built` or `NotSpaceOnly`, with no `SpaceChanged`, and verifies the new extent's vertex bytes reach the draw.
- The existing development branch was fast-forwarded locally to main before this pass. The same focused safe
  suite passed in the baseline and candidate trees; the address-draw executable compiled but its GPU case was not
  run under lavapipe.
- Verbose ccache statistics attribute all cumulative errors to an input changing during compilation. There is no
  configured ccache log to identify old input paths. The controlled baseline and candidate refreshes added no
  errors; no cache or configuration was modified.
- Khronos validation was inserted in the candidate copied-run check without VUID, unassigned or
  synchronization-hazard output. StopReport remains enabled. No shader-cache input changed.

## Sparse multi-extent validation follow-up (2026-12-29)

- The `PartlyMappedVertices` regression now expects no reuse when a registered sparse range has an interior hole.
  Single-prefix reuse expectations remain unchanged.
- Matched the baseline and candidate with the same focused suite in Lima. Each run passed topology,
  sparse-run import, copied sparse-run import and retirement; both `/dev/udmabuf` host-import cases skipped.
  The address-draw test target compiled but was not run on lavapipe because its null-address GPU path is unsafe.
- Khronos validation 1.4.335 was inserted in both sparse-run checks. No VUID, unassigned diagnostic or
  synchronization hazard appeared. This does not replace Apple GPU or physical PRAGMATA testing.
- The targeted helper overlap check found no matching exported-function changes; the broad current-main scan
  remains inconclusive on existing unrelated overlaps.
- Keep the sparse copy fallback until a physical trace and a tested BDA table design can measure and safely
  address its high-water allocation and zero-fill cost. It reads and stores committed extents only. Do not remove
  the second commitment scan without preserving the topology recheck.
- Use Lima `main` for a clean pre-edit baseline and `player-priority-candidate` for candidate builds. Both share
  the persistent ccache. Do not add a worktree for routine comparisons.
- Three old validation source trees and the linked submodule Git data remain untouched. Estimated recovery is
  about 8.6 GiB on the Mac plus 2.4 GiB inside Lima; see the matching entry in `DEVELOPMENT_STATUS.md` for the
  exact paths. Obtain approval before removing any of them.
- The export-root filename inventory found no PRAGMATA conversion backup, recovery artifact or `.dylib`; 55
  unsigned RxPlayer/RxProbe IPA files remain. No LiveContainer data was inspected or changed.
- StopReport remains enabled. No player build, CI, remote build, release, game upload or shader-cache change was
  made.

## Sparse BDA hole-safety follow-up (2026-12-29)

This checkout is on `codex/pragmata-performance`, based on current main `76a578b9`. The BDA table lookup grants
each entry's permissions to its full `[begin, end)` span, so one direct entry cannot safely span uncommitted
interior holes. The direct sparse path now accepts exactly one committed prefix beginning at the registered range
start. `SparseDirectBdaRange` constructs the production ABI entry and is used by the host regression, which checks
its end, device address and permissions, rejects accesses into holes and across the prefix end, refuses multi-extent
direct imports, and compares fresh versus reused entries for unchanged topology. Cache reuse continues to require
matching committed extents and host-import identity. Multi-extent sparse ranges use the copied path, which
zero-fills holes and writes back only committed extents.

The candidate topology test and two sparse-run CTests pass 3/3 with Khronos validation 1.4.335 inserted and no
VUID, synchronization, unassigned or missing-layer diagnostics. The clean `76a578b9` baseline passes the same
three CTests 3/3. Their logs are `../RecompileX-linux-env/validation-runs/main-76-address-hole-topology.log` and
`../RecompileX-linux-env/validation-runs/candidate-address-hole-topology-final.log`. Lima cannot open
`/dev/udmabuf`, so the GPU cases select copied storage; lavapipe cannot validate direct imported-memory BDA
behavior or null-address GPU loads. Candidate and baseline build-ID scans now both report zero after repairs
limited to their new validation output trees.

The targeted overlap check found no matching PS5 exports for the new helpers or touched reuse entry points. The
full scan searched 901 open PRs but remains inconclusive for older comparisons, recorded in
`../RecompileX-linux-env/validation-runs/pr-overlap-76-address-hole.log`. Xcode/iPhoneOS SDK preflight, strict
ARM64 iOS syntax and shell syntax checks for local build/package scripts pass. StopReport remains enabled. No
shader-cache inputs changed, and no player build, Apple link or package was started. The host/Vulkan preflight is
complete; the next runtime evidence is a physical iPhone test. There is no FPS or title-compatibility claim yet.

## Previous local pass (2026-12-29)

This checkout is on `codex/pragmata-performance`, based on current main `291f7fa0`. PRs #34320, #34376, #5609,
#5925 and #6188 were compared individually. #34320's immutable address-space retention is already adapted;
the current pass adds exact committed-range topology checks and host-side hole, topology-change and recorder-owner
coverage. #34376's one-layer depth-view canonicalization remains in place with store-back and synchronization
coverage. #5609 remains deferred because stage relocation changes serialized shader-cache data; #5925's submission
lookahead is tied to a broader stack; #6188 requires an Apple Mach-memory read path and ordering proof. The current
relevant open overlaps (#33946, #34213, #34229, #33175, #33537 and #34383) were reviewed and remain separate
proposals. No upstream stack was blindly cherry-picked.

Opt-in profiling now splits saved pipeline replay into read/hash, expansion, decode/identity and Vulkan creation
times, and indirect CPU reads into broad lease-finish and total read time. Synchronization and StopReport sampling
remain unchanged until a comparable physical trace identifies a cost. StopReport stays enabled.

The same 19 Vulkan CTests pass on baseline and candidate: 18 pass and the pipeline-cache-data case skips in both.
The final verbose candidate log contains zero validation warnings or VUID errors after correcting both the
unsupported mesh-stage bit and its unmatched shader-read access bit. The host retirement test passes on both
trees, and `agc_address_space_topology` passes on the candidate. `agc_host_import_sparse` and
`agc_host_import_retire_snapshot` skip because `/dev/udmabuf` is inaccessible in Lima. The GPU address-draw test
target compiled but was not executed because lavapipe cannot safely validate its null-address path. No PRAGMATA
frame trace was available; there is no FPS or title-compatibility claim. No player build was started.

The branch overlap scan checked 911 open PRs and could not confirm 439 comparisons. The requested PRs and the
directly relevant overlapping proposals were inspected from their current patches; those targeted comparisons are
resolved, while the broad scan still has 439 unconfirmed comparisons. Xcode 27.3/iPhoneOS SDK preflight, strict
iOS-target syntax checks for the new helper and Vulkan flag expressions, and shell syntax checks for build/package
scripts pass. No iOS player link or package was built. Set `APS5_PROFILE_DRAW` before process startup to collect
indirect lease-finish/read totals and pipeline replay phase totals. StopReport remains enabled. The next performance
milestone is physical iPhone validation; stable 30 FPS remains the first target, followed by 45–60 FPS.

## PRAGMATA performance: next steps after the third December 28 pass

**P0.** The user builds the player and sends the log of a run that stays on the title screen for a minute
and then starts a new game.

1. Title: compare `[rescache] address-based draws` and `address-based dispatches` (reused against refused),
   `[commits] by kind`, `[draw] pipelined` drains and pictures per second with the log of `0de32fdd`.
2. First scene: `[draw-copies]`, `[working-set]`, "made again after an eviction" in `[texture-cache]` and
   `[detached-images]`. If the plain buffers in `[gpu-memory]` stay above 500 MiB, find their owner.
3. Clock: compare the MHz and fast-core share of StopReport before and after the `[thread-priority]` line about
   slow pictures. Keep the policy, move it to the start of the run or remove it by that result.
4. Three times per picture the packet thread waits for the GPU to read indirect arguments, 2.0 s per 10 s.
   One of these reads covers a 2 MiB range whose bytes never change.
5. GPU: 63 to 68 ms per picture cap the title at about 15 pictures per second.

Source review at `f42273424e963b645f59e37492ccfaee95ad8d52` confirms direct views spanning imports can be reused.
Sparse cut views are only accepted when one committed range exactly covers the exposed prefix. The current
“partly mapped view across imports” refusal count also combines sparse and cut topologies, so it does not prove
that every refusal has the same cause. A safe multi-run path must split BDA entries at committed extents, leave
holes as validated zero ranges or faults, and revalidate the range topology and import identity. `collectUnbacked`
only creates zero ranges for bounded gaps; removing the current check alone is unsafe.

The depth-storage cache already shares identical full keys. Distinct-key allocation sharing needs evidence that
guest ownership, format, mapping, layer coverage and write ordering are equivalent. Indirect draw processing already
uses the GPU path for imported ranges with unresolved writers and takes the settled CPU path only with a no-pending-write
proof. The reported unchanged 2 MiB range is not identifiable from source alone. Pipeline replay rereads, hashes,
expands and decodes modules per use, but the 47.1-second total also contains Vulkan pipeline creation; measure those
phases before retaining decoded modules. `APS5_REALTIME_AFTER_SLOW_WINDOWS` remains disabled by default. The proposed
StopReport v24 handoff is not in this checkout. Obtain a current physical trace and same-GPU validation before widening
these paths.

The local Apple Silicon validation environment is now available: the current main baseline builds in an ARM64 Linux
guest with x86-64 Rosetta translation, lavapipe and Khronos validation 1.4.335. The focused current-main suite had
18 passes and one intentional pipeline-cache-data skip. This verifies the existing depth-storage reuse, settled
indirect-read ordering, pipeline replay and opt-in thread-priority behavior on llvmpipe. The address-draw GPU cases
remain unvalidated there because lavapipe does not guard the null-address loads those cases exercise. The host
cannot provide a PRAGMATA frame-time comparison or a current title trace. Keep StopReport enabled and compare the
same title scene and interval before widening sparse reuse, sharing distinct depth keys or retaining decoded modules.

## PRAGMATA performance: next steps after 0de32fdd (historical)

**P0.** The user builds the player and sends the log of a run that stays on the title screen for a minute.

1. Compare `[rescache] address-based draws` (reused against refused), `[draws]` kind `BDA`, `[draw] pipelined`
   (drains and waiting for room), the `key` phase of `[dispatch] driver phases other queues`, and pictures per second.
2. If address-based draws are now reused and the title is still slow, the serial chain is next: about four
   times per picture the packet thread waits for all queued draws and then for the GPU to read indirect
   arguments. Half of those reads return the bytes that were there before.
3. Compute queue: indirect dispatches that use the address table are built anew each time (0.75 ms in the
   device call). Give them the reuse that draws have.
4. Command buffers: about 40 per picture. Each costs processor time in MoltenVK and in four system threads.
5. GPU: 70 ms per picture caps the title at 14 pictures per second. Render targets that share memory are
   written back and loaded again, about 250 MiB each way per picture.

## PRAGMATA performance: next steps after the second December 28 pass (historical)

**P0.** The user builds the player, starts PRAGMATA twice and sends the second log. The first start may
still build shaders the last run did not reach. No saved shader is discarded by this pass.

1. Compare with the log of `a8277875`: pictures per second in the opening, `shader prepare` in the
   processor lines, `texture caches released`, `[storage]` evictions by reason (71 and 1,611 MiB per
   10 seconds on the title), `[lock] queue 0x0` at site `fill` (1,177 ms per 10 seconds), and `[gputime]`.
2. Ask the user to choose the frame-rate mode in the game's own graphics options. It turns off ray-traced
   reflections and strand hair. This is the title's setting, not a change in RecompileX.
3. Commit thread: 625 address-based draws per 10 seconds cost 1.9 ms each against 0.3 ms for a reused one.
   Let `ShaderResources::noteReusable` accept a space with extra parts that are all direct imports, and
   record them in `directRegions`. `[rescache]` says if they are copied instead. Test on a GPU that runs
   `agc_driver_address_draw_space_reuse`; lavapipe crashes there.
4. Async compute queue: 21 indirect dispatches per picture at 3.3 ms each, and the packet thread waits for
   them. The content key takes 0.6 ms, the prologue 0.2 ms, the device call 0.4 ms.
5. GPU: render targets that share memory are written back and loaded again, about 270 MiB per picture. A
   proof that the later target is fully overwritten would remove most of it.
6. StopReport: scan title memory less often and time 1 picture in 30 instead of 1 in 5.

## PRAGMATA performance: next steps after the first December 28 pass (historical)

**P0.** Picture rate on the title screen and in gameplay. Keep StopReport, the game libraries, object
caches, saves and the working memory limits as they are.

1. The user builds the player and plays the opening, the title screen and the first gameplay scene.
   The first run rebuilds every shader, so the second run is the one to judge.
2. Read these lines of the next log:
   - `[texture-cache]`: textures cached and made again per 10 seconds in gameplay. Thousands mean the
     scene needs more texture memory than there is room for, not a wrong order.
   - `[draws]`, part "indirect": how many draws went to the GPU side, and why the others did not.
   - `[rescache] address-based draws not kept for reuse`: the reason that now dominates.
   - `[address]`: spaces moved after an allocation change against rebuilds.
   - `[gpu-query-pools]`: creates, failures and requests past the shared pools, beside any MoltenVK
     counter buffer warning.
   - `[gputime]`: GPU busy against idle time per picture.
3. If the GPU becomes the limit: stop copying render targets that only share memory. The pairs with
   the most bytes are 3840x2160 format 36 against 1920x1080 formats 66, 20 and 50 at the same base.
   This needs a proof that the later target is fully overwritten.
4. If the commit thread stays the limit: let address-based draws with image views across several
   imports be reused, and hold the GPU mutex for less time in the asynchronous compute queue.
5. Check Dreaming Sarah and Mortal Kombat: Legacy Kollection at 60 pictures per second.

## PRAGMATA graphics performance follow-up at 788c62e (historical)

The statement below that several mesh records need a new shader interface was settled by the pass above.

**Current P0:** improve PRAGMATA rendering performance while preserving shader caches, converted game libraries, saves, StopReport, and existing Dreaming Sarah/Mortal Kombat behavior.

Latest physical follow-up after `bcfb880e`: zero working-set GPU completion waits, peak reported working set 6,643 MiB, but title-screen performance remains 2–5 FPS. One interval recorded 12,648 MiB of direct storage-image uploads and 12,519 MiB of partial write-backs; average GPU busy/idle time was 43.7/208.5 ms per frame. The user reports 38 remaining MoltenVK timestamp-allocation errors. Preserve the memory-management improvement and StopReport.

Source audit shows that unchanged resident storage images already bypass upload when epoch, write-stamp, pending-write and content proofs hold. Uploads follow changed guest bytes or DCC keys; partial write-backs preserve pending GPU output for guest-visible memory/overlapping resources. The direct paths are GPU detile/retile through a host import, not necessarily CPU readback. The provided interval lacks storage cache create/hit/eviction and upload-reason counts, so a safe byte-elimination rule is not established. Existing draw-recipe hit telemetry needs the `[recipe] draw` pre-check miss/attach line to separate lack of eligible direct draws from cache misses. The recipe does not cover indirect mesh draws.

Safe multi-record GPU mesh processing needs a shader and embedded SPIR-V ABI change: current `MeshArguments.comp` consumes one guest record and driver admission requires one record. That changes pipeline-cache inputs. Do not proceed with that cache-invalidating work until the user approves. The narrow `imageResolveUs` interval reset omission is fixed and covered by a focused reset test. No player build or cache change was made.

The latest physical report after revision 70f840c7 measured 36.1 FPS in the opening, 3–6 FPS at the title screen, and about 0.1–1.5 FPS during gameplay. One interval reported 19,358 MiB cumulatively reclaimed over 152 GPU completion waits, plus 4,037 MiB guest imports, 338 MiB detached images, 9,982 ms of resource-binding attribution in a nominal 10-second interval, and 276 MoltenVK timestamp allocation failures with fallback. StopReport remains enabled. The reclaim total is cumulative, not simultaneous memory.

The emergency path previously bypassed the normal cooldown and called the full retained-pool trim. It now admits one bounded emergency pass per second while process-available memory remains at or below 768 MiB, and rearms after availability exceeds 1 GiB. Without a measured GPU deficit, emergency release requests the existing 64 MiB margin; with a deficit, it requests the measured shortfall plus that margin. The targeted overload evicts oldest free, non-slab allocations, capped at 64 evictions and at most a further 64 MiB beyond the requested target; live allocations and reusable slabs are preserved. A remaining GPU deficit can trigger another bounded callback after required completion. Critical idle trimming uses the same 64 MiB incremental target. When Vulkan reports a real working-set shortage, the existing measured shortage handling and queue-safe wait remain available.

Draw resource reporting now splits resource-plan construction from deferred image resolution and image-table lookup. Upload, descriptor update, and other time remain separately reported. The reported 9,982 ms is not assumed to be time inside Vulkan descriptor-bind calls. The next physical trace should compare these phases alongside live/ever import bytes, detached-image ownership counts, working-set waits and frame rate.

Guest imports have separate current-live and process-lifetime successful-import counters; the reported 4,037 MiB cannot be labeled live or cumulative without the exact report field. Detached images still referenced by recorded/in-flight commands are retained for correctness. The earlier compatible array supersession path remains; this work does not release unsafe in-flight resources.

The periodic gpu-query-pools report now shows query-pool create success, direct failure and backoff-deferred counts, even if timestamp reads did not complete. MoltenVK's internal allocation fallback may happen after vkCreateQueryPool returns success, so those counters cannot prove or catch an internal driver fallback. Timestamp pool capacity and detailed sampling limits remain unchanged; excess ranges continue to use the existing dropped-range counter. The new counters are instrumentation only and do not change shader-cache inputs.

The existing indirect path skips broad completion only when imported argument and count ranges are proven settled. Other CPU record-reading paths remain where writes are unresolved or mesh multi-record semantics cannot be expressed by the current argument shader ABI. Do not remove those checks without a validated per-record design.

Strict GCC WorkingSetRoom tests and ASan/UBSan pass with LeakSanitizer disabled; a source-fragment harness checks targeted pool eviction. Full Vulkan/AGC build, same-GPU validation-layer test, and physical performance validation remain pending. No player build, workflow, cache change, shader change, game-library change, or save change was made. Preserve StopReport and retest Dreaming Sarah/Mortal Kombat frame rates before making compatibility claims.

## Earlier PRAGMATA graphics follow-up at 81db2bb/3de26b8 (historical)


The user reports one PRAGMATA graphics interval with 14.9 GiB cumulatively
reclaimed across 220 working-set rounds, 217 of which called the GPU completion
path. This is cumulative work, not simultaneous memory use. The user also
reports CPU-side indirect mesh draw work, repeated binding overhead and failed
GPU timestamp-pool allocations. StopReport remains enabled because PRAGMATA
force-closes early without it.

Source review at `81db2bb275305c69782d7cc6abde750a32cf583e` found that
WorkingSetRoom could run a second full GPU drain shortly after a prior drain
had restored room. It now applies a bounded adaptive cooldown after a drain
while usage stays near the existing budget, and returns to the normal polling
interval after the working set is comfortably below that threshold. Memory
limits and resource-release ordering are unchanged.

Timestamp query-pool allocation failures now use a 100 ms exponential retry
backoff capped at 3.2 s, rate-limited diagnostics, and at most one failed pool
allocation attempt per batch. Descriptor-set binds through the draw command
state are memoized only for the exact same bind point, pipeline layout, set
index and descriptor-set handle; command-state invalidation and layout changes
clear the affected memo state. This avoids redundant bind commands, but does
not establish that duplicate resource objects are being removed.

The indirect mesh path remains conservative: multi-record and count-buffer
mesh draws can require CPU-side handling because the current guest mesh-argument
ABI supplies one argument address to the shader. Reworking this needs a
correct per-record shader/argument design and validation; no such change or
shader-cache-affecting change is included. Pending storage-image writes still
use their required synchronization. No measured PRAGMATA performance result is
available for these source changes.

Four focused host tests cover working-set cooldown and emergency cleanup,
descriptor binding memo behavior, indirect lease-finish decisions and storage
array replacement identity. They passed strict GCC warnings and ASan/UBSan.
WorkingSetRoom uses a type-only Vulkan header shim because Vulkan SDK headers
are unavailable here. No full AGC build, Vulkan validation-layer test, GPU
comparison or player build was possible. Dreaming Sarah and Mortal Kombat 60 FPS
compatibility is not newly validated. The next player validation must keep
StopReport enabled and compare the same scene, workload and reporting interval,
including working-set rounds/waits, indirect path counts, binding time,
timestamp-pool failures and gameplay frame-rate checks.

#### Player-build compile fix review at a7ef98ef

The user-reported Xcode compile error was in `CommandState::BindDescriptorSet`:
`DeviceFunctions::cmdBindDescriptorSets` is declared as a plain Vulkan
function pointer, while `Context::tracked` accepts only `TrackedFunction`
members. The call now uses `Context::Resolved`, which supports the plain pointer
and the existing per-call resolver fallback. Other modified tracked calls were
matched against `Context.hpp`; the remaining `context.tracked` calls refer to
`TrackedFunction` members. Draw and ShaderResources direct descriptor calls
already use `Resolved`.

The focused host regressions and strict warnings remain passing; this workspace
cannot compile the full AGC target or run an Apple SDK build. No player build or
workflow was started. The source correction is awaiting independent review and
local Mac mini compilation.

#### Follow-up source review at 3de26b8e

The cooldown now checks iOS process-available memory at most once every 50 ms while a post-drain cooldown is active. At or below the existing 768 MiB process reserve, the pass bypasses the adaptive delay and requests the existing 64 MiB idle-release target even if Vulkan reports no working-set shortage or GPU telemetry is unavailable; unavailable process-memory data never triggers the override. If Vulkan budget remains short, the existing ordered release and queue-safe completion path still applies.

Descriptor memoization now follows the existing `CommandState::Begin(..., suppress)` setting: when suppression is disabled, every non-null descriptor set is bound and memo state for that bind point is invalidated. With suppression enabled, exact bind-point/layout/set-index/set matching remains in effect. The audit found direct graphics binds only in no-recording-state fallback paths; command begin, invalidation, secondary command execution and pipeline-layout transitions clear the tracked state.

For imported indirect argument and count ranges that `Recorder::PendingWriteSettled` proves have no pending GPU writer, CPU record/count reads no longer call the broader `FinishLeaseWrites` completion path. Count ranges are now checked even when the argument range is already settled. Pending image, label/copy, unimported and unsettled paths keep their existing synchronization and conservative behavior. CPU reads remain where draw semantics need per-record mesh handling; this change removes a redundant global wait, not the record data dependency.

A cached, clean, smaller array image is now retired when a strictly larger image for the same base, layout and DCC identity is created, even when the cache remains under budget. Dirty entries remain protected. In-flight references still follow recorder retention and queue completion. This addresses superseded array allocations without touching shader code, shader cache keys or cache directories. Cropped multisample depth shadows remain separately keyed by extent because those images may still be referenced by recorded commands; no unsafe shared-shadow reuse was introduced.

Added host tests cover the emergency threshold, unknown memory, 50 ms throttling, cooldown bypass and idle-release request without a Vulkan shortage; descriptor suppression disabled/enabled transitions; settled argument/count completion decisions; and exact storage-array supersession identity. Focused GCC strict-warning and sanitizer tests are run locally. Full AGC compilation, Vulkan validation-layer testing, GPU comparisons and physical performance validation are unavailable here. StopReport remains enabled; a player build is still required before any frame-time, reclamation or 60 FPS claim.


The Game Troubleshooting and Development ChatGPT project maintains the routine
development instructions in this file on `icbto09/RecompileX` main. Before
starting work, Codex reads the latest published version and this file.

Published tasks carry the user's standing authorization for routine development
within repository rules and the user's restrictions. Validate locally, check
workflow triggers and include `[skip ci]` in commits. Push only by fast-forward.
CI builds require separate explicit user authorization. Keep game files,
credentials, secrets and private transcripts out of uploads.

Codex records progress by task title at each meaningful milestone and before
pausing for user input. Include validation results, relevant commits and any
evidence or decision needed to continue in [Development status](DEVELOPMENT_STATUS.md).

## Persistent autonomous execution policy

- A blocker affecting one task does not block the development session. Continue
  independent, authorized and technically feasible implementation work.
- Do not end a session after only diagnosing a problem, recovering repository
  access, completing an investigation or preparing a plan.
- Do not request repeated authorization for previously authorized
  implementation, local testing, documentation or validated publication.
- When one path is blocked, proceed with applicable work and return to it when
  possible. Before ending, review outstanding tasks for additional authorized
  work.
- Pause only when remaining work genuinely requires user input, explicit tool
  approval, physical-device testing, unavailable external resources or a
  consequential architectural decision. Follow sandbox approvals and repository
  security controls at all times.

## Mandatory remote-build preflight and minute conservation

Codemagic has reduced the user's reported free monthly macOS allowance from
500 to 250 minutes. Treat provider minutes as scarce. Before recommending any
provider build:

- Complete every locally feasible compile, regression test and strict warning
  check; validate shell and Python scripts.
- Audit platform-specific APIs, framework imports, direct and transitive linker
  dependencies, generated build configuration and the complete downstream
  packaging, integrity, provenance and artifact-delivery path.
- Record platform-only checks that cannot run locally and the risks they leave
  open. A Linux result does not establish an Apple SDK compile or link.
- Name the smallest sufficient manual target and justify its expected time.
- Obtain independent review and explicit user authorization before any
  provider execution. Do not dispatch or retry builds automatically.
- No paid Codemagic build without explicit authorization for that specific
  run. A green Linux suite alone cannot justify an Apple build: audit Apple
  API availability, framework/link inputs, generated target settings and final
  IPA/ZIP packaging first.
- Consolidate related fixes, prefer local Mac mini builds, and reuse only
  source-verified LLVM/ccache and recovery artifacts. Document remaining
  platform-only risks and a concrete reason for every proposed paid run.
- Use `tools/ios/preflight-rxprobe.sh` on a clean checkout before the
  integrated LLVM pipeline. Its exact-revision stamp can skip only the
  duplicate host suite in `build-rx-probe.sh`; full toolchain settings,
  compilation and post-link/package checks remain mandatory.

This is a permanent gate for Codemagic, Bitrise, GitHub Actions and any other
provider. Do not upload game files, device logs, SDK resources or credentials.

## Unified local Mac mini build policy

- The user's verified integrated RxProbe baseline is revision
  `1ef6d96957bd179e3a3ebc6d475b1315c4e8bcc9`; preserve its LLVM cache and
  verified outputs. Routine integrated builds are local on the Mac mini, not
  provider builds.
- The maintained entry point is `tools/ios/build-local.sh`; install the
  stable `$HOME/recompilex-build.sh` wrapper with
  `bash "$HOME/RecompileX/tools/ios/install-local-build-launcher.sh"`.
  The permanent user command is `bash "$HOME/recompilex-build.sh"`.
- The driver must hold an exclusive lock before build-state or repository
  changes; require a clean, non-divergent `main`; synchronize by fetch plus
  fast-forward only; pin one full source revision; use unique revision-bound
  build/log/artifact paths; run the complete Apple/host preflight; and reuse
  only a complete compatible LLVM cache. Keep previous verified artifacts and
  the latest-success pointer separate from current attempts.
- `status`, `log`, `errors`, `artifacts`, `verify`, `doctor` and `help` are
  inspection-only and must never fetch, change the checkout or start a build.
  An incompatible LLVM prefix is a hard stop unless the user explicitly
  supplies `--allow-llvm-rebuild`; the normal command must not rebuild it.
- Keep lifecycle state atomic and bounded, preserve failure logs, distinguish
  interrupted work from validated success, and only publish success after app
  provenance, IPA, LiveContainer ZIP and manifest verification. A detached
  local run may use `nohup` and `caffeinate`; do not let a terminal disconnect
  stop it or permit duplicate builds.
- Test the orchestration with temporary Git repositories and mocked build
  commands. Do not use this local driver to trigger GitHub Actions, Codemagic,
  another provider, game-file uploads or release publication.

## Authorized Git recovery

If standard Git transport fails at the managed proxy, use the sandbox's
authorized elevated read-only fetch, requesting tool approval when prompted:
`git fetch origin main`. Inspect HEAD, remotes, status and ancestry first; then
fast-forward only if local work is an ancestor of fetched `origin/main`. Never
reset or discard unique commits or edits to recover repository access.

## Current tasks — PRAGMATA runtime (P0); Preview 4 suspended

- **Release rule (user, December 27).** Each release brings at least one newly confirmed game, unless it is a larger feature
  release. Preview 4 and the website wait for PRAGMATA: it must start reliably, reach gameplay without a stop and run at
  a frame rate the user is happy with.
- **P0 — Player build with less wired memory on the Mac.** With the user's approval, run
  `bash "$HOME/recompilex-build.sh" player` and install the IPA together with tweak version 23.
- **P0 — PRAGMATA: the very large programs at the start of a new game.** Metal builds them: 1,339,897 SPIR-V words
  in 86 s, 1,272,956 in 56 s, 736,913 in 31 s and 276,086 in 5 s. Leave the phone in a new game for several
  minutes, then see in the log if the level loads and if a second start is short. To shorten the first one, take the
  code from the `[slow-gpu] code of program` lines and make it smaller: see why it falls back to two lanes per invocation
  (`[spanned-wave]`), and accept the phone's own NaN bits in half-precision math, which shrinks one of the
  title's programs by 40 %. Both discard stored shaders.
- **P0 — PRAGMATA: the surface of the Moon.** The target with the normals is noise there, while the triangle numbers
  and the depth are right. Take a picture report on the title screen and look at
  `code of program` for the pixel shaders of the draws with four colour targets: how they compute texture
  coordinates and their gradients from the triangle, and which level they sample.
- **P0 — PRAGMATA: GPU memory below 8,192 MiB.** Look for `[working-set]` lines. If they say `without enough
  room`, the scene needs more than fits: next are the images that wait for the GPU after an eviction (about
  340 MiB), and title memory that no shader reads. `unattributed_usage` should have fallen to about 190 MiB.
- **P0 — PRAGMATA: reads of memory that is not mapped.** Look for `PRT aperture` (what the title declares) and for
  `a shader used` with an address: "is mapped now but was missing" confirms the cause of the hang at 21:02. If those lines are frequent, objects are missing for a frame; then take new mappings into the table
  of work that has not started. If the GPU still stops, read `fault record` and the `region` of the
  shared list (0x810 bytes: 512 items, then the counts of waiting items, busy groups, reads and writes).
  `loop guard` lines for a program of more than 100,000 words mean that groups still wait for each other.
- **P0 — PRAGMATA: GPU memory in the second loading screen.** The 13:15 run passed it. If a later run stops there: hold
  fewer batches in flight while the device is short, and look at the 875 MB of sampled textures.
- **P0 — PRAGMATA: play the first scene of a new game.** The 18:48 and 20:16 runs stopped there for GPU memory. Next: let one
  image serve all arrays of a shadow map (about 260 MiB), find out why 352 MiB of evicted images wait for the GPU, and name
  the 577 MiB of buffers. Then the imports of title memory (4.4 GB): which of it no program reads.
- **P0 — PRAGMATA: new shaders stop the game.** Metal took up to 23 s for one shader and two minutes in all, with up to
  4.7 MB of Metal source each. The 20:16 run did not repeat it. Look at why these programs become so large.
- **P0 — PRAGMATA: images outside the cache.** `[detached-images]` lists them with their holders, `[depth-memory]` the layered
  copies. About 250 MiB had no known owner in the 17:58 run.
- **P0 — PRAGMATA: storage images at the limit.** `[storage] ... evictions by reason` had 28 `cache eviction` in ten seconds
  on the title screen in the 18:48 run (2,324 before). In the scene, one image could serve all arrays of a shadow map.
- **P0 — PRAGMATA: the picture after the new conversion.** Compare the Moon, the keys of the ray tracing trees and the
  picture before and after.
- **P0 — PRAGMATA: does the new order between passes hold?** It did in the 17:58 run, up to the stop for memory. The log says
  `graphics passes are ordered by one shared buffer`.
  If a program is reported with `left a loop that did not end`, the GPU hangs or the picture has new faults, repeat the
  run with *Faster graphics passes* off. If only the new way fails, compare the list, the shared buffer and the fences on
  the Mac, with a clear, a scan whose groups wait for each other and a sort in eight passes that use only addresses.
- **P0 — PRAGMATA: texture tables.** Look at `[textures] image tables replayed`: the counts after it say why a table was
  resolved again. In both runs of December 27 it happened about five times a frame, 10 ms each, after changes of
  depth surfaces elsewhere.
- **PRAGMATA: indirect dispatches wait for the draw thread.** The queue worker stops until `draw-commit` has recorded all
  before it: `packet drains by opcode` 0x16 (indirect dispatch) 174 and 0x93 (wait for memory) 145 times in ten
  seconds, 3.5 seconds in all. Record indirect dispatches on that thread too, as direct ones are.
- **P0, first priority — the effect of the GPU's own shader math.** Turn *Faster shader math* on. The first start builds
  all shaders again, so judge the second one, on a cool phone. Compare with the 21:15 run: 92 to 111 pictures in ten seconds
  in the opening screens, the GPU busy for 65 to 78 ms of a frame. `[gpu-costs]` shows what the four small programs take now (about 46 of
  74 ms). The user's goal is 30 frames a second from the first screens on. If a picture has new faults, switch it off
  and compare; then look at programs that need exact results.
- **P0, first priority — PRAGMATA: draw counts read back from the GPU.** On the title screen and in the level the queue worker
  waits about five times per frame, 1.24 of ten seconds, to read the count of an indirect draw. Let the GPU read the
  count, or prove that no pending write covers it: 223 of 228 reads found the value unchanged after the wait.
  The cause is known: `ClassifyIndirectDraw` sends the draws of a mesh program to the processor (`non-vertex path`,
  1,000 to 5,600 of 4,000 to 8,800 draws in ten seconds) unless there is one record and no count (`meshGpuSide`). Extend that case:
  write the mesh arguments of each record with a compute program, zero for records past the count, and draw indirectly.
  Another 1.3 to 2 seconds go into `bindings` in `[draws]`, and mostly 4 to 11 seconds a window in the new game's scene.
- **P0 — PRAGMATA: depth metadata read back.** `storeBackClearedHtile` waits for the GPU when a program that is not
  recognized wrote the metadata. Log that program.
- **P0 — PRAGMATA: do frames of the game and of the GPU overlap?** In the opening they do not. Count the title's polls of the flip
  status to see whether it waits for the flip or for a GPU label.
- **P0, first priority — PRAGMATA: frame rate.** The title screen runs at 2.7 to 2.9 frames a second
  (`b89cc87c535`), at 3.0 to 3.2 with fewer dispatches a frame (`e48c2601a7e`). The title keeps its graphics option, so
  compare runs with the same count of `DISPATCH_INDIRECT` a submission on queue 0x0. In the log look at:
  - `player: processor ms`: which threads use the time besides `draw-commit`, and the sum of all.
  - `[draw] pipelined`: the time per recorded draw (665 us before) and the drains of the queue.
  - `[present]`: the GPU's share of a frame (118 to 160 of 380 ms now, 20 to 50 before).
  - `[refresh-waits]`: images that still wait for the GPU. There is no such line when none did.
  - `unnamed` in `player: processor ms`: MoltenVK's thread is among them (2.6 of ten seconds in the 17:58 log).

  Compile the driver for the A12 and newer (`-march=armv8.3-a`, for faster atomic operations) together with the next
  change that discards the stored shaders: the instruction set is part of their key.

  Where the GPU is the limit, as in the opening screens: smaller half-precision math on the phone (its own NaN bits,
  native minimum, maximum and reciprocal) and no fault checks on constants that were all readable. Both discard stored
  shaders, so ask first, and only if the title screen turns out to need them. The copies between images that share
  memory take 9 ms of a frame there (`[storage-pairs]`).

  If something looks wrong or stops, repeat the run with "Draw on more cores" off. Next are the mesh draws
  whose arguments the CPU reads after waiting for the GPU (about 20 ms a frame), the lookups of draw targets (0.4 of
  ten seconds) and the images that are copied to and from title memory in every frame.
- **PRAGMATA: storage images in the level.** One frame reads about 620 MB of images from title memory
  and writes 350 MB back, because the cache is held at its smallest size of 512 MB while memory is
  short. See whether it grows once memory is free.
- **P0 — PRAGMATA: damaged keys of the ray tracing trees.** 201,642 keys in the 16:20 log, two of 756
  rows in the 10:56 log, none in the 17:59 log. If the log has `left a loop that did not end`, take the `region` lines after
  it: the rows the key programs wrote, the digit counts, the output of each pass and the sorted list.
  The first of them that is wrong names the step. Then test that step with `APS5_NO_ATOMIC_STAGING=1`,
  `APS5_NO_WRITTEN_SHADOW=1`, `APS5_UNUSED_MEMORY_FROM_MIB=0` and `APS5_DIRECT_MEMORY_FOLDER=` (empty).
  `APS5_LOOP_LIMIT=0` turns the limits off, `APS5_ORDERED_SHARED_ATOMICS=0` the lane order,
  `APS5_NO_SLOW_DISPATCH_PARTS=1` the parts and `APS5_SLOW_BATCH_MS=0` the separation too.
- **Coherent loads as atomic loads on Apple devices.** `APS5_COHERENT_ATOMIC_LOADS` is part of the
  shader cache key, so turning it on discards the stored shaders. Do it together with the next change
  of the recompiler that discards them anyway.
- **PRAGMATA: the costliest compute programs.** Before the level load one dispatch over
  1920x1080 takes 14 to 17 ms per frame. Its code (2,356 words, no loops) is in the 02:48 log.
- **Other titles after this change.** Open Dreaming Sarah and Mortal Kombat once. Whether they map
  768 MiB, where the file and the empty memory start to matter, is not known.
- **PRAGMATA: about 0.2 GB of Metal memory without an owner.** Another 0.4 GB were second copies of depth
  images and are gone. It is not leftover shader text: at the
  end of the 13:15 run the heap samples show 45 MB for the Metal source that MoltenVK's pipeline
  cache keeps and 42 MB inside Metal itself. The first part is compressed now. Measure the pipelines next.
- **PRAGMATA: images over empty memory.** Creating an image imports its memory and so takes it into
  use, although its first contents are zeros. In the 14:41 run images took about 430 MB this way, and
  one sampled array of 128 MiB another 112 MB; at the end some 400 MB there still held only zeros.
  Clear such images instead.
- **PRAGMATA: the remaining copies.** Draws with a depth surface force about 24 GB of stores per
  run and dispatches without a proof 30 GB (`0x751157d400`, `0x766ad96800`, `0x766adaa100`). A better
  proof changes the recompiler's sources, so do it with the next batch.
- **P1 — Refusals that time cannot cure.** A pipeline Metal refuses for its size is still tried
  three times with 12-second pauses, at the draw and before every start. MoltenVK returns the
  same result code as for a compiler process that iOS ended, so tell them apart first.
- **P0 — Heap of about 1.45 GB.** The parts outside the recompiler are done.
  Left: image modes, which each plan stores with spare room, and the copies of shader code. Mostly blocks of 1 to 32 KiB that are not touched again. A
  prepared shader with 3.6 KiB of code keeps 19 KiB in the recompiler, three copies of its
  code among them, and PRAGMATA prepares about 5,300. Count the registry's own copies too.
  The recompiler part changes its sources, so do it together with the next item.
- **PRAGMATA: more mesh scenes.** A title's LDS and the staging of vertex values must fit in
  32 KiB together. If Metal refuses a pipeline for that, the `[pipeline]` line names the
  sizes: put the LDS in a buffer, as `DeviceMemoryLdsBytes` does for compute.
- **With the next change to the recompiler's sources:** report a larger
  `maxMeshOutputMemorySize` in the MoltenVK build. It is still 32,760 bytes, which is no
  longer a real limit. The driver raises it only for mesh programs that emulate barycentrics,
  because the limit is part of the shader cache key and changing it for all discards the cache.
- **P0 — PRAGMATA: speed.** The heavy scene runs at 12 to 16 frames per second and the GPU
  is busy for 53 to 57 ms of each frame. The waits for DCC keys are gone. Next: the program
  that takes 16 to 23 ms alone (`0x7507d39100` in the 20:36 run), then the copies between
  images and guest memory (per frame 124 MB in, 134 MB out and 95 MB shadow, 11 ms). Most
  copies in are for a `shadow` reason and most copies out for a `storage refresh`: the
  title places 1920x1080 images in the memory of a 3840x2160 image, and each change of use
  writes one back and reads the other. The old content is probably dead: find the first use
  of each image (a full overwrite by a dispatch, a clear or a full-screen draw) and skip both
  copies when it covers the image. The
  draws take 11 to 14 ms. The game draws its output at 3840x2160 although the library
  reports a 1080p screen.
- **P0 — PRAGMATA: memory.** 7.5 GB in the heavy scene: 3.7 GB are the title's own memory,
  1.85 GB storage images (none was evicted, so the scene uses them all) and 0.5 GB idle
  buffers. Only 0.2 to 0.6 GB are left for the rest of the phone, Metal's compiler included.
- **P0 — Large shaders in the player, for every title.** Until now only the tweak
  handles them. When Apple's compiler ends, compile for size (MoltenVK has no option for
  it, so the Metal call must be replaced as the tweak does). A refused pipeline is now
  tried again and built before the title at the next start. Make such shaders smaller: share repeated code with `SpirvOutline`, split functions that are too
  large, and make MoltenVK keep `DontInline` functions, which SPIRV-Cross does not.
- **Later hurdles for PRAGMATA:** no multisampled storage images, and `v_permlanex16_b32` beyond the host
  subgroup. If area 0 runs out again, take space from areas 1 and 2.
- **Keep the shader cache across app updates.** The player now sets
  `ANYPS5_SHADER_CACHE_DIR` to its caches folder and moves an existing cache there. Not
  built yet. A size limit is missing: PRAGMATA's start alone writes about 3.4 GB.
- **Build the video player library for the phone.** `libSceAvPlayer` and
  `libSceAvPlayer.native` stored the game's memory, file, event and log functions and
  called them at guest addresses, which closes the app on iOS at the first video. The
  source converts them now. The library contains FFmpeg and uses Apple frameworks, so
  `tools/ios/build_library_cross.py` cannot build it: it needs a Mac.
- **Convert the remaining stored guest functions.** `libSceNpCommon` has the same
  fault, listed in [the debt fragment](debt/changes/fix-json2-stored-callbacks.md).
  PRAGMATA does not import it.
- **Adopt the scene life cycle in the player.** Then remove
  `set_linked_sdk.py`. The game's SDL window is created without a scene, and
  LiveContainer stops attaching windows by itself once the application delegate
  answers `application:configurationForConnectingSceneSession:options:`, so the
  player must attach every window. Test full screen, folded and unfolded, the
  display modes and the menu on the phone.
- **Separate — duplicate SDL Objective-C classes.** Both `libSceAgcDriver` and
  `libSceAudioOut` link `SDL2-static`. Not related to the transfer; no change
  without evidence of a fault.
- **Deferred — Preview 4 release readiness.** Keep the approachable style of the
  December 17, 18 and 19 prereleases. The draft in
  [`docs/releases/recompilex-preview-2026-12-23.md`](../releases/recompilex-preview-2026-12-23.md)
  separates the long first compile, cached recovery stages and final
  packaging. Do not call PRAGMATA playable or present the library's Ready
  state as successful launch. The user-created draft is visible through the
  authenticated GitHub API at the requested title/tag and targets revision
  `405ab8039d5a3dbb6d85fa46dbbe037a1bb1ec39`; its body is empty. Its only
  asset is `RxProbe-CURRENT-unsigned.ipa` (29,046,299 bytes; API digest
  `sha256:2ea4b03745aa57b22294eaa36d06e1e1efc28b1effffa7ff98c7caa236dd561a`).
  Binary download is unavailable through the current GitHub API tool, so this
  digest does not establish local archive integrity or build provenance. The
  manifest, conversion report, compatible empty player and checksum asset are
  absent. Verify all four standard release assets and populate the draft body
  before final approval. The public December 19 player remains a candidate
  until compared with this converter's embedded `PlayerUpdate.zip`. Never
  substitute an untested artifact. Do not publish.
- **Suspended — Website and guides.** Preserve existing branding, screenshots, converter,
  progress/history and input-mapper routes. Feature PRAGMATA's confirmed
  conversion/package/installation/library/entry milestones without suggesting
  gameplay. Keep Dreaming Sarah and Mortal Kombat compatibility claims
  separate, update the iPhone guide for cache preflight, cooperative pause and
  resume, package retry and automatic installation, and preserve the PC guide.
  The GitHub About field still has its previous description; the release notes
  draft is not yet in the remote release body. Do not deploy or resume release
  preparation until the user reprioritizes it.
  The new website content is source-only until a manually authorized Pages
  deployment; do not dispatch one here. The exact repository description is
  supplied in README and must be applied in GitHub About settings if the
  settings path is available.
- **Release 4 evidence limitations.** The workspace has no PRAGMATA screenshot,
  locally downloaded Preview 4 artifact, manifest, SHA256SUMS file or latest
  conversion report. One draft asset's server-reported metadata is known but
  its bytes are not. Do not fabricate graphics or exact Xcode/SDK/deployment-
  target, embedded PlayerUpdate, license inventory or checksum information. Existing
  Dreaming Sarah screenshots are approved and remain in use. Request a
  PRAGMATA screenshot and artifact/report when available.

## Prior implementation tasks and preserved history

- **Unified Mac mini build automation.** Preserve the user-reported verified
  integrated build at `1ef6d96957bd179e3a3ebc6d475b1315c4e8bcc9` and the 83-
  archive LLVM prefix. Maintain `tools/ios/build-local.sh` plus the stable
  home launcher; do not make routine integrated builds use a provider. The
  driver must keep read-only commands read-only, synchronize clean `main` by
  fast-forward, keep every attempt separate, require explicit LLVM rebuild
  authorization, and publish its latest-success pointer only after complete
  app/provenance/archive verification. Stage subprocesses inherit the kernel
  lock descriptor so orphaned descendants cannot overlap a later build; a
  synchronized orchestration update must hand off the same attempt and lock to
  the revision-matched worker. Use `log --follow` for live output. Register the
  historical Mac baseline only with the `migrate-baseline` command, which must
  fully reverify the saved source revision, compiled app provenance, IPA, ZIP
  and manifest first and must not replace a different newer success. The
  stable launcher initializes Homebrew and AppleClang, preserves the existing
  ccache path, and uses a 4 GB ccache limit; four-job LLVM builds remain gated
  by explicit `--allow-llvm-rebuild`. Do not share a revision-bound preflight
  across attempts without proving all compiler/SDK/dependency inputs match.
  The portability/lifecycle hardening is published in `72d4d3de30243a64ec68301c1df0641c088a4280`; the 30-test Linux process/preflight suite passes. The first M4 run at `9f3e6edb8cf0f33eaccad48174df9a18cd42a06c` confirmed launcher setup, doctor, LLVM cache validation and historical baseline migration, then exposed two host-preflight portability defects before any integrated build. The detached-worker test now verifies failure state and lock release without asserting a platform-specific message; the launcher uses Bash built-ins to resolve script paths and tests the PATH-selected Homebrew command before its absolute fallback. These corrections still need read-only M4 preflight acceptance. Preserve the LLVM prefix, existing cache and migrated baseline. The next priority after preflight is a new IPA for physical PRAGMATA testing.
  See [iOS local build instructions](IOS.md#unified-local-mac-mini-build).
- **Earlier PRAGMATA compilation termination (superseded by the later completed run below).** The
  previous user report said 12/93 jobs completed, Part0064.cpp took 3,757.7 s,
  and the process stopped with Part0000.cpp active. The 7.39 GB kernel lifetime
  footprint peak and 13 MB last available-memory reading make resource pressure
  plausible, but no Jetsam or other cause has been confirmed. The current source
  keeps 8 MiB whole-function source units, adds instruction/label weights,
  reduces repeated declarations for large function sets, and uses compact
  non-inlined arithmetic helpers at explicit complexity thresholds. Ordinary
  units keep `-O1`. Compiler scheduling starts serially, admits up to three
  ordinary workers after a successful small unit at documented memory
  thresholds, and serializes large functions, high instruction/label counts
  and assembly. Successful iOS cache objects can release generated C++ once
  their ARM64 object and digest verify. Synthetic host measurements and the
  23/23 CTest plus 9/9 toolchain tests are recorded in
  [RECOMPILER.md](RECOMPILER.md). The final Linux run passed the 310-case host
  suite (298 passed, 12 existing skips), CTest 23/23, toolchain tests 8 passed
  with one CLI-comparison skip, the 70-case PKG sanitizer run, and convention,
  debt and diff checks. Next required evidence is the user's local
  integrated `rxprobe-toolchain-ipa` build, then PRAGMATA conversion journal
  through native compile/link. Linux validation is not Apple SDK or physical
  acceptance. Preserve the LLVM pin and do not initiate a provider build.
- **Completed PRAGMATA conversion recovery milestone (historical).**
  The latest user report for installed revision `799a2775790c162f12b1b87c0709e74cf144f603`
  says 839 compiler jobs completed over 84,258.5 seconds (about 23 h 24 min),
  producing 1,298,573,720 bytes of object data; linking then completed in 1.2 s.
  Packaging stopped at the app's former 1 GiB per-member policy. The linked
  `Game.dylib` size was not included in the report; object bytes are not its
  size. Preserve the existing `Documents/ConvertCache/PPSA02530` (about 1,701
  items / 1,189,971,602 bytes, user-backed-up) and do not invalidate or delete
  it. The safe app packaging profile now permits a 3 GiB individual member and
  3 GiB total expanded IPA, while retaining the ZIP32 archive/member wire
  ceiling of 4,294,967,294 bytes, ZIP integrity checks, unsigned app/template
  checks, ARM64 Mach-O/install-name/export/dependency checks and LiveContainer
  wrapping. No actual output IPA or ZIP sizes are available yet; loader and
  LiveContainer real-world size ceilings are not established by these parser
  limits. After linking, the converter copies and revalidates the library into
  `Documents/RecompileX-Linked/<attempt>/Game.dylib`, with a manifest recording
  its digest/size and the base IPA digest. The user can retry through **4.
  Package Game** using the same base IPA and retained library, without compiling
  again. Recovery is host-tested; no linked PRAGMATA binary was available here
  to exercise its actual size.
- **Physical preservation-stage interruption (user-reported on the integrated build at `6cbfb6ef95f56034d9a7ea962a9f56afbe7580f8`).** Cache preflight reported 838 verified object hits, one expected assembly miss and zero uncached C++ bytes. Translation took 51.8 s, compilation 21.1 s and linking 1.2 s. The app then force-closed at `preserve linked output…`; `Documents/RecompileX-Linked` was absent. The journal recovered the newest interrupted attempt. This confirms the existing cache identity worked for 838 objects. It does not establish the exact preservation failure or library size. Source review found a second `InspectBase` after linking and before `PersistLinkedGame` creates the recovery directory. The base already passed the same inspection before conversion. The fix reuses only its framework-name list, reports the checked 64-bit linked size before recovery work, and checkpoints validation, hashing, copying, manifest writing and publication durably. `InspectGameLibrary` reads bounded headers/load commands/export metadata and streams the hash; it does not load the whole library. A 1 GiB+1 sparse synthetic library test injects an interruption after 256 MiB of copy, then succeeds in a fresh attempt with digest and manifest validation. Compiler diagnostics now identify the assembly input as `Image.s`/assembly instead of the `-I` option. The precise physical cause remains unconfirmed; physical retest is pending.
- **Completed cache preflight and restart-recovery implementation (historical).** Before compiler jobs, validate
  each existing object and digest sidecar against the unchanged `recompilex-object-cache 1`
  cache key inputs; report verified hits and each miss reason without deleting
  or rewriting any old cache entry. Ask for explicit in-app authorization when
  more than one C++ miss, at least 64 MiB uncached C++ source, a C++ unit at
  least 8 MiB, at least 100,000 instructions, or a function at least 16 MiB is
  involved. The latest physical preflight validated 838 objects, one expected
  assembly miss and zero C++ bytes; preserve those compile identity inputs.
  Pause stops new compiler admissions and
  allows active in-process Clang calls to finish; those calls are not safely
  interruptible. A durable **Resume Conversion** path reopens folder/base
  selection after app restart/reboot/update and re-enters the same validated
  cache path. Translation and any unfinished job may repeat; completed atomic
  object-cache entries survive. Linking is brief and retries from verified
  objects if it did not produce the persistent linked artifact. Do not call
  this exact stage resumption. Packaging is independently retryable from the
  retained verified library. Compiler performance work and compiler argument
  changes remain separate so the 799a277 cache is not invalidated.
- **Deferred compilation-time investigation (historical priority).** The latest run
  completed all 839 jobs and linking, but the report does not identify per-job
  durations, cache state or exact linked-library size. Keep the existing LLVM
  pin, source partitioning, optimization and cache identity unchanged for the
  packaging recovery milestone. Use the next locally reviewed diagnostic
  build only after the current source changes are independently reviewed; do
  not start it here.
- **Dreaming Sarah gameplay milestone (initial interactive scenes achieved; full offline acceptance remains open).**
  The user reports that physical iPhone Duo testing on December 15, 2026,
  demonstrated interactive Dreaming Sarah gameplay through LiveContainer with
  graphics, music, sound effects and GameSir G8+ controller input. Treat the
  first interactive scenes as physically validated; full playthrough,
  save/load persistence, repeated-launch stability and broader compatibility
  remain open. The supplied screenshots show gameplay and the main menu.
  The fifth targeted AGC artifact's first rendered frame, Vulkan
  instance/device/surface/swapchain initialization and functional presentation
  remain validated. Earlier guest-memory, formatting, save-data and AGC
  relocation corrections remain validated.

  **Display issue resolved:** the unfolded-launch black screen with audio is
  fixed in the December 18 preview (user-confirmed after **8. Update
  RecompileX**); the PC route's player base still predates the fix. An earlier portrait launch rendered in the upper
  left; landscape-before-launch restored centered fullscreen. Preserve both
  reports and investigate the lifecycle root cause without hardcoded device
  dimensions. Earlier crash logs record an unbridged libc
  `(anonymous namespace)::RetainLocale(GuestLocale::Facet*)` callback at offset
  `0x118b1c` and a separate `/savedata0/-saveindex` miss. Those are prior
  diagnostics, not the status of the newly reported gameplay session. Keep the
  exact typed guest bridge validation and resume that trace if the abort
  reappears. Do not modify gameplay logic for the branding task.

  This initial gameplay milestone is previous physical evidence; complete
  offline on-device recompilation remains the overall acceptance goal. The
  earlier reports of translation or compilation termination are superseded by
  the later user report that all 839 compiler jobs and native linking
  completed; the current P0 is packaging recovery and preservation of that
  work. Phase E package
  inspection/extraction is preserved but deferred while the user-provided
  PRAGMATA game folder is available locally on iPhone.
  Preserve native ARM64 recompilation,
  LiveContainer compatibility, C++ as the reference backend and the Linux
  conversion pipeline. Do not add JIT, an interpreter backend or conventional
  emulation. Do not initiate a remote build.

- **Official RecompileX branding.** The user-provided branding archive is
  authoritative. The supplied README, logo, AppIcon master and genuine
  Dreaming Sarah screenshots are integrated; the original AnyPS5 README and
  its 17 translations are archived under `docs/upstream`. The native RxPlayer
  build retains the `RxPlayer` executable and bundle ID while adding the
  RecompileX display name and iPhone/iPad icon metadata. The local unsigned-IPA
  branding tool produces a separate IPA and LiveContainer ZIP, rejects signed
  input and verifies existing member hashes. Tests cover 414 PRXs and preserve
  `Game.dylib`, runtime, resources, manifest, entitlements and branding through
  conversion and targeted PRX replacement. The 1280x640 social preview is
  prepared. GitHub repository settings could not be changed: the connector
  reports admin permission but has no About/topics/social-preview update tool,
  and `gh repo edit` returned HTTP 403. The copy-ready description is in the
  README. See the exact WSL command in `docs/dev/IOS.md`; neither the original
  IPA nor its game binaries are changed by the tool. The user has physically
  confirmed the official icon and RecompileX display name inside LiveContainer.
- **Official RecompileX website milestone complete.** The user confirms the live homepage renders official branding and the first gameplay milestone. Keep the existing converter, release assets, progress/history and input-mapper routes. Do not redeploy or pursue history caching/progress optimization absent a correctness issue. Cloud read-only checks of the five public routes were denied by outbound network policy; they are not independently confirmed in this session. See `docs/dev/WEBSITE.md`.
- **Earlier large-executable compiler investigation (superseded as the immediate blocker).** The previous 12/93-job run, its 7.39 GB kernel lifetime peak and 13 MB last available-memory sample remain historical evidence with an unknown termination cause. The later user report confirms 839 compiler jobs and native linking completed. Keep prior whole-function translation, bounded source emission, adaptive scheduling, compiler diagnostics and cache validation. Do not modify optimization flags or cache-affecting arguments during the packaging-recovery step; separately investigate why the completed compile took 84,258.5 seconds.
- **Integrated iOS build portability correction — local validation only.** At `f7102d6bcd9332511142872d24478e852ed961c6`, the user's Mac passed host preflight (280 cases: 269 passed, 11 skipped), CTest 4/4, the reported dense translator/image tests, and a locally built/cached LLVM 18.1.3 toolchain at pinned revision `c13b7485b87909fcf739f62cfa382b55407433c0`. Integrated Xcode 27.3 compilation then exposed a `std::max` mismatch between `std::uint64_t` and `std::filesystem::file_size`'s `std::uintmax_t`. Normalize filesystem sizes with checked 64-bit conversion before aggregation; preserve per-file errors and total-size overflow checks. Add a portable test using unsigned source/destination types that are compile-time distinct. No IPA was built and physical PRAGMATA acceptance remains pending. Preserve the installed LLVM cache identity and use the next local build only after the correction's host tests pass. No provider build is authorized.
- **Second local integrated build blocker — Apple task VM peak field (user-reported, source `85303ca7c7716983818cbca5fee4a6ed11d6aa5c`).** The local Mac host preflight, 70/70 PKG sanitizer tests, iPhoneOS SDK 27.3 target settings and revision-bound stamp passed; the existing LLVM 18.1.3 install was reused. Xcode 27.3 stopped after 39 seconds because `task_vm_info` has no `peak_phys_footprint` member. Public XNU 11215.1.10, the iOS 18 generation, defines `ledger_phys_footprint_peak` in task VM info revision 3; its kernel fills this with the lifetime maximum of the physical-footprint ledger when the requested count includes revision 3. Use that supported kernel lifetime value, request only `TASK_VM_INFO_REV3_COUNT`, and separately validate returned counts for current `phys_footprint` (revision 1) and the revision-3 peak. Do not substitute resident-size peak or call the lifetime maximum conversion-only peak. The player overlay has a separate current-footprint call site and must validate its revision-1 result count. The local Mac must perform the next Apple compile; no IPA or physical PRAGMATA retest exists yet.
- **P1 — compilation performance after cache-preserving recovery.** The later device run completed 839 jobs and linking, but took 84,258.5 seconds; the user's report has no per-job durations, so the pathological cost distribution is not known. Existing source partitioning, compiler flags and object identity remain unchanged for recovery. Native linking completed in 1.2 s on this report. Output packaging and LiveContainer gameplay are still pending.
- **P0 — PRAGMATA startup compatibility, following the later physical conversion milestone.** The native library now loads, guest memory initializes and execution reaches the entry point, then stops at a branch with no translation or bridge. Trace the missing target and expected general translator/bridge coverage; audit the 16 duplicate SDL class warnings separately. Graphics, audio, controller input, gameplay and save/load remain pending. Do not add a title-specific patch without evidence.
- **Deferred Phase E — native PS5 PKG inspection and plaintext extraction.** Preserve the physically accepted CNT `0x0100` table rule, inspection and extraction actions, descriptor-anchored transaction, and embedded four-file self-test. The 2026-12-21 04:17 physical run extracted all four synthetic files/264,955 bytes but failed a folder-input eligibility assertion; the latest one-result correction remains pending device retest. Do not initiate an extraction-only build. Protected PRAGMATA PFS layout/payload remains unsupported; no protected-content extraction, decryption, key acquisition, entitlement bypass or DRM circumvention.
- **Deferred PFS ingestion milestone.** Revisit only after the large-game translation work or if required by the primary path. First establish an independently testable plaintext layout and metadata contract for accessible, unprotected input; retain checked ranges, source identity, bounded reads, safe paths and transactional publication. Do not infer converter readiness from readable metadata.
- **Deferred on-screen touch controls.** Do not divert this cycle into controls or unrelated gameplay expansion.
- **Physical extraction progress and eligibility discrepancy (user-reported 2026-12-21 04:17:32 UTC, iOS 27.3 / LiveContainer).** The corrected descriptor-anchored path extracted all four synthetic files and reported 264,955/264,955 bytes. Source SHA-256 `978485529ae58b6c9753a46b371b0b9e8e653efaf8c9b1d4b894548c9e5c70ba` and manifest SHA-256 `3eb8ad683182efe52cba230d80276c5f8b4d0a020b1b147fc64b138e58eeeb6b` verified. Six of six entries parsed, directory structure passed, preliminary executable status was reported candidate, but extracted eligibility was false; the later self-test directory check reported candidate. The diagnostic was `self-test extracted directory validation assertions failed: directory structure and bounded SELF/x86-64 ELF header checks pass; full SELF segment validation runs during conversion, and full conversion readiness is not assessed here`. Cleanup passed; elapsed 0.01 s. Available-process-memory samples were 8,572,139,728 bytes before and 8,570,452,176 after, not peak readings. Physical extraction is now demonstrated, but the self-test is not accepted and individual file hashes were not reported by this run.
- **Eligibility investigation and correction (host-validated; physical retest pending).** Source review found extraction and the self-test's later check both call `ValidateGameDirectoryInternal` on the same published output; extraction used the inspected CNT title ID and the self-test used the pinned synthetic title ID. The inspection already asserts the package title equals that pinned ID, and `gameInputEligible` is set with preliminary `Candidate`, so no deterministic code-path explanation for the reported disagreement was found. A post-promotion visibility/timing difference remains possible but unconfirmed. The extractor no longer validates the published directory internally. The self-test performs one validation after extraction returns and reports that complete result, including executable classification and the exact diagnostic; it checks candidate/eligibility consistency. After extraction completes it attempts all four member SHA-256 checks before deciding eligibility assertions, and reports each result plus any validation reason. The actual **7. Convert Game** folder picker sends the selected directory to `RxConvert::ConvertGame`; `ValidateGameDirectory` is only a preliminary structural/candidacy check and is not the converter's full SELF validator. Full conversion readiness remains unestablished by this self-test. Regressions cover normal propagation, expected-title mismatch with all four hashes still reported, repeated temp/Documents-style extraction, cleanup, descriptor ownership and race-safe scratch cleanup. No remote build was run.
- **Earlier confirmed iOS extraction failure (user-reported 2026-12-21 02:13:11 UTC, iOS 27.3 / LiveContainer; later descriptor fix extracted the fixture).** The source CNT and manifest SHA-256 values matched their pinned digests; 6/6 records parsed, but 0 files extracted. The exact diagnostic was failure opening component `[0] private`: EPERM, errno 1, `trusted sandbox alias resolved=no`. Cleanup passed after 0.01 s. Available-process-memory samples were 8,571,877,584 bytes before and 8,570,910,928 after; these are not peak-memory readings. This confirms the immediate failure is opening `/private` one component at a time during absolute parent traversal. The earlier December 20 generic ancestor report did not identify the component or errno and remains preserved as earlier history.
- **Descriptor-anchored extraction hardening.** `Main.mm` directly opens Foundation-provided `NSTemporaryDirectory()` and Documents with `O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW`; it passes a retained descriptor and OS-provided identity path into the shared transaction engine. Descendants, staging, exclusive file creation, cleanup and no-replace publication remain descriptor-relative and no-follow. The old path-based host API retains its strict traversal. Recursive cleanup now verifies each named inode before removal, and failed `fdopendir` calls close their duplicated descriptors. Self-test scratch cleanup only removes a directory whose device/inode still match the created private directory. Linux tests do not simulate iOS sandbox permissions.
- **Paid-build preflight and cost controls.** The Codemagic 61/62 test failure at `638c6c047d0c0a8233633eca67106a5649dc5ee7` was a platform-dependent expected-alias assertion, not an extractor error. `tools/ios/preflight-rxprobe.sh` now runs the full host suite, strict checks, deterministic fixture tests and PKG sanitizers before Zydis/LLVM work; on macOS it also audits a generated base iOS Xcode project with target-scoped settings. The revision-bound stamp skips only the duplicate host suite later. Keep the pinned LLVM source fetch because the app compiles `cc1as_main.cpp`, which is absent from the cached prefix. No paid build or workflow was started. Follow `AGENTS.md` and `docs/dev/IOS.md`: complete local Mac validation and independent review before any specific user-authorized provider run. Do not recommend a paid build solely from Linux success.
- **Offline plaintext self-test resource milestone and earlier failed run.** The user-reported Xcode 26.6 / iPhoneOS SDK 26.5 compile/link at source `78c34a8226001d140482bd49d388660ef2d8ca08` succeeded, though final artifact verification at that time failed over a flat bundle-resource expectation; the local layout verifier correction is recorded below. A December 20 device run verified the embedded source and manifest hashes and parsed 6/6 records, then extracted 0 files with an old generic ancestor error. The December 21 report above supplies the exact EPERM. Do not mark extraction accepted until both the self-test and manual Documents route pass on device. Do not confuse the four-file synthetic fixture with game data or conversion readiness.
- **RxProbe resource-verification correction (Apple compile succeeded; final artifact verifier mismatch).** The user manually ran `rxprobe-toolchain-ipa` at source `78c34a8226001d140482bd49d388660ef2d8ca08`; Xcode 26.6 / iPhoneOS SDK 26.5 compiled and linked ARM64 and reported `BUILD SUCCEEDED`. The app provenance and non-installable app-recovery archive were reported verified, but final packaging stopped because Apple placed the two generated resources directly at the `RxProbe.app` root while the verifier expected `Resources/`. The user reports IPA CRC success and expected embedded resource sizes and hashes; the artifact was not fully verified and at that verification stage the self-test had not yet been run; the later physical run and failure are recorded in the current P0 bullet above. CMake, `NSBundle` lookup and the strict verifier now use the actual flat layout; tests cover missing, modified, permission-mismatched resources and exact flat IPA paths. CMake fixture regeneration explicitly replaces its own existing generated outputs while ordinary generator use still refuses overwrite. Package-only recovery can avoid another compilation if the retained recovery archive is available and its source-bound app provenance passes; it was not available in this workspace, so recovery is not confirmed. Use the corrected package helper from WSL/Linux (`cp -Rp`, `zip`, `unzip`) or macOS (`ditto`, `zip`, `unzip`); both paths run the same full validation. Do not call the compiled app or user-reported ZIP a validated deliverable. Do not start another build unless the retained archive cannot be retrieved or package-only verification fails; keep the compiled source revision distinct from the verifier-fix commit.
- **Historical P0 foundation — Phases A–D physically accepted December 17, 2026; Phase E now advances the overall offline-conversion goal.** Phase B's streaming game IPA packager (`tools/ios/probe/GamePackage.*`, RxProbe **4. Package Game**) was built (Codemagic run 11, `fca60ee7`) and packaged Dreaming Sarah on iPhone; the user reports the installed result works. Phase C on-device compilation and linking are accepted: generated code, base-IPA link inputs and in-process compile/assemble/link were implemented and host-tested; Codemagic build `5a16ed4a` physically matched challenge and `Part0013.o` results with Linux. Phase D (`tools/ios/convert/Convert.*`, RxProbe **7. Convert Game**) converted Dreaming Sarah offline on-device in 27 minutes (1,625.9 s), and gameplay was confirmed December 17, 2026. The full Linux run matched the PC converter byte for byte. Phase A's fresh random native challenge IPA was physically accepted December 16, 2026 in Airplane Mode. Preserve native ARM64 ahead-of-time recompilation, the C++ translator, Linux pipeline and LiveContainer. Do not add JIT/interpreter/emulation or use precompiled Dreaming Sarah code for final acceptance. These milestones do not satisfy the fresh-original-PKG acceptance test. A future Apple-targeted RxProbe build requires full local preflight, independent review and explicit authorization.
- **P1 RxPlayer enhancements (library, quit, diagnostics and display options tested; touch controls deferred).** The user now explicitly prioritizes native PS5 package handling and PRAGMATA compatibility over on-screen controls. Items 1, 2 and 4 are implemented and host-tested (see Development status and [iOS](IOS.md#game-library)): the player opens on a branded library, games live in `Frameworks/Game-<title ID>.dylib` with `RxGame-<title ID>.json`, a three-finger tap opens the in-game menu, *Quit to library* ends the process because a running guest cannot be unloaded, and the overlay shows thermal state because iOS has no battery-temperature API. Display modes Fit, Fill, Stretch and Zoom were confirmed on the iPhone. Keep all previous LiveContainer file-game/signing behavior; touch controls remain deferred until explicitly reprioritized.
- **Pages upstream release revision recovery implemented; independent real-asset preflight pending.** The user confirms the website is live. The release commit may be absent from the fork; `build_web.py` fetches the exact trusted AnyPS5 commit into a temporary bare repository, verifies its SHA and AST-parses only. Tests cover malformed revisions, fetch failure, mismatch and cleanup. Use `bash tools/preflight_pages.sh` in WSL for full local assembly. Cloud release/route requests were denied by proxy/network policy; no independent archive or route check is claimed.
- **Third targeted AGC artifact (complete; physical test recorded).** The
  third user-started Codemagic build
  compiled, linked and NID-patched one library with zero failed steps. Its
  archive manifest records source `6a5cb512ce5c9c6ff5042d4c125a688fe92a6132`,
  all 52 recursive submodule revisions and the arm64 iPhoneOS 18.0 / SDK 26.5
  target. The PRX hash and manifest were independently verified. This artifact
  was installed and physically tested; it confirmed the driver reached shader
  creation before the fixed-address conflict. Do not repeat historical
  artifact recovery or start a provider build here.
- **Fourth targeted AGC artifact (built, repackaged and physically validated).** The
  user-started Codemagic build at
  `1665abf6010f38176fbd21bbae5ad5d65d267c79` completed successfully. Its
  verified PRX has 7,289 exports and 21 dependencies. Against the third PRX,
  it adds `_9M1E1rWbprA`
  (`AgcDriver::DriverDetail::RetargetPs5DriverMemory(unsigned long long)`) and
  `_B5UaduP2azc` (`AgcDriver::DriverDetail::DriverMemoryBase()`), removes no
  exports, and retains the same architecture, platform, deployment target,
  SDK, install name and dependency list. Replacement allows only these two
  additional NIDs and rejects any removed, renamed or other added export. The
  original IPA was safely repackaged and installed through LiveContainer. The
  device confirmed runtime relocation at `0x7000400000`, 2 MiB size/alignment
  and `overlapHost=0`. The AGC relocation issue is physically resolved. The
  next issue at that time was Vulkan instance creation; the fifth artifact
  later validated Vulkan initialization and rendered the first frame.
  Preserve this artifact and do not initiate another provider build.
- **Fifth targeted AGC artifact (first frame, Vulkan and presentation physically validated).** The user reports the Ratalaika Games publisher splash filled the display on first launch through LiveContainer on iOS 27.3. The loader omitted unsupported portability enumeration; MoltenVK created the instance/device and a three-image swapchain. Textures, audio resources, menu graphics and fonts loaded through C2 boot. The user later confirmed interactive gameplay through LiveContainer. Preserve the unfolded-launch black-screen report, the portrait upper-left crop and the closed-landscape-before-unfolding workaround. The older libc locale callback crash and missing save-index observation remain historical diagnostics, not the status of the newly confirmed gameplay session.
- **Linux Mach-O inspector hardening (complete).** Regression coverage validates
  platform identifiers, load-command conflicts, export trie and symbol
  handling, CPU/file types, universal bounds and version normalization against
  malformed fixtures and a local real AGC PRX. Preserve IPA
  compatibility/integrity checks and never commit the PRX or downloaded
  archive.
- **Next P0 — fully on-device native recompilation.** The user has now
  confirmed interactive Dreaming Sarah gameplay in tested scenes. Begin the
  intended offline flow in order:
  choose a local PS5 game, recompile x86-64 to native ARM64, link against
  RecompileX libraries, export an unsigned IPA, import/sign through
  LiveContainer, and play. No PC, remote compilation, game upload, JIT,
  interpreter backend or conventional emulation. RxProbe phases A–D and the
  compiler/player architecture below define the staged implementation.
- **RxProbe and signing evidence (Phase A P0, accepted December 16, 2026; kept for history).** The published CoreGraphics correction addresses the prior actual ARM64 link failure for `CGRectGetMidX`/`CGRectGetMidY`; no retry has occurred. The duplicate `-lobjc` warning remains advisory, and Xcode's default Objective-C runtime linkage is preserved. This refinement creates the configured build directory before CMake opens its log and adds a regression for a missing initial directory. The target-scoped Release audit checks the selected SDK version and accepts framework dependencies from either `OTHER_LDFLAGS` or RxProbe's generated Frameworks build phase; unparseable Apple project representations are diagnosed as uncertain, while confirmed missing dependencies and post-link Mach-O mismatches remain fatal. Deployment versions are normalized; an unset Objective-C runtime build setting relies on Xcode's default with an explicit advisory. A separately named `RxProbe-compiled-recovery-not-installable.tar.gz` contains the `.app` tree and source/toolchain/hash/mode provenance; bounded extraction revalidates the app before package-only retry. Provider collection keeps this archive separate from installable IPA/ZIP/manifest deliverables and also retains it with failure diagnostics. Local GCC tests cover fresh build directories, dependency representation, recovery archive round trips, tampering, extraction safety and packaging without recompiling. This Linux workspace cannot run AppleClang, CMake, `xcodebuild -showBuildSettings`, Apple's generated project or physical LiveContainer validation. Do not claim an iOS build result. After independent review and explicit authorization, the smallest next platform check remains the manual RxProbe target (30-minute cap; successful duration not measured); then test fresh challenge export/import/native execution on iPhone. Preserve the user-reported 250-minute monthly Codemagic budget; never send game files, private logs or credentials to a provider.
- **Codemagic native builds.** Keep the manual M2 workflows on trusted
  GitHub main. Preserve the original unsigned IPA and verified ZIP across
  providers. The ZIP resolves the reported Safari installation prompt. The
  libraries workflow now builds the player as well, publishes both player
  artifacts and uses the shared MoltenVK/package helpers. Actual Codemagic
  execution remains user initiated.
- **iOS libraries and Dreaming Sarah.** The fifth targeted AGC artifact is
  physically validated for first-frame rendering and Vulkan presentation.
  The earlier locale callback fix belongs in `libc.prx`; the manual
  `recompilex-libc-library` Codemagic workflow builds `libs_libc` and its
  declared dependencies, skips unrelated FFmpeg only in this guarded targeted
  mode, verifies recursive source/submodule provenance before compilation and
  records replacement binary exports and hashes. The matching local
  baseline/replacement commands accept `--library libc` and enforce exact
  exports, architecture, platform, deployment/SDK, dependencies, install name,
  source ancestry, binary hashes, ZIP integrity and unchanged IPA members.
  Replacing libc does not rebuild `Game.dylib` or the full player. Existing
  AGC and libc replacement records are checked in sequence; a previous entry
  for a library is validated against the current IPA by its latest record.
  The original unsigned IPA must remain untouched. The user later confirmed
  interactive Dreaming Sarah gameplay, but did not identify the exact libc
  artifact revision used in that session. Keep the earlier callback crash as a
  historical diagnostic and do not claim artifact-specific physical
  validation without that provenance.

  The fullscreen diagnostics touch `libSceVideoOut.prx` and
  `libSceAgcDriver.prx`; they are separate from the libc crash fix. A device
  run that needs those new measurements must include those binaries too. Do not
  initiate a remote build here. Keep game files and device logs out of GitHub
  and provider uploads.
- **Fifth-IPA AGC-to-libc replacement.** The baseline generator now preserves
  and verifies every recorded PRX export list. A second historical issue was
  traced to an older replacement-tool version that updated the AGC hash and
  size but left its 7,287-entry export list in the embedded manifest. The
  narrowly scoped recovery accepts only the user-identified AGC binary hash,
  its verified latest replacement provenance, and exactly the two authorized
  added exports. It writes a recovery record and complete 7,289-export list to
  the generated baseline; libc replacement carries that corrected metadata
  forward. The user successfully ran this recovery against the actual fifth
  AGC IPA, verified the full 7,289-entry export list and all 414 bundled PRX
  binaries, and passed artifact ZIP integrity and extracted libc binary
  hash/size checks. The remaining local replacement failure is limited to
  four additive libc exports from the locale callback correction. They are
  traced to internal guest bridge templates and aggregate classification data;
  no existing exports were removed or changed.
  The replacement policy now permits only those four names for libc and still
  rejects all other additions and removals. Regression tests cover them and
  retain the sequential AGC recovery flow. No artifact modification, build or
  full game recompilation is needed. The user can rerun the existing WSL libc
  replacement command if needed. Interactive gameplay is now physically
  validated in tested scenes; exact locale artifact provenance, full playthrough
  and save/load coverage remain open. Holding the iPhone in landscape before
  launch remains the validated fullscreen workaround.
- **WSL local IPA replacement.** The user's WSL checkout is `$HOME/RecompileX`;
  the original unsigned IPA is in the local converted-games directory. Preserve
  that IPA and write the replacement to a separate filename. Its supplied
  full-library source revision is
  `abb1ee929055b745966af8a4d634b5a0ea01b092`. Extract the selected targeted
  artifact's own manifest and PRX, verify their hash from that manifest, compare actual IPA
  and artifact exports, create the baseline from the supplied source revision,
  and use the same target manifest for replacement. Do not reuse an earlier
  PRX hash or manifest.
- **Native recompilation architecture.** Retain C++ as the reference backend.
  Recompile guest code into native machine code. Prioritize LLVM IR
  recompilation, direct ARM64 generation, and fully offline on-device Mach-O
  generation, supported signing and loading, and LiveContainer compatibility.
  Investigate native execution feasibility thoroughly before concluding that
  platform restrictions prevent it. Do not pursue an interpreter backend or
  conventional emulation. Keep the two-instruction interpreter only as an
  independent diagnostic for checking generated ARM64 instruction data. Do not
  expand it into a general-purpose interpreter.
- **On-device compiler roadmap.** Record and follow phases in strict priority
  after Dreaming Sarah: (A) generate a random native ARM64 challenge, construct
  a Mach-O and package it into a local unsigned IPA template, export/share it,
  then verify generation/package/install/execution as distinct stages;
  (B) import local `Game.dylib` and base RxPlayer IPA, validate them, insert
  the dylib, and export an unsigned IPA using an in-process ZIP library;
  (C) port native symbol resolution and linking from `tools/ios/convert_game.py`,
  initially evaluate in-process LLVM LLD and LLVM APIs, PRX exports, dependency
  order, runtime, install names/rpaths and SDK compatibility; compare outputs
  with Linux reference results; (D) progressively port ELF/extraction, C++
  relinker, Zydis, translator, image generator, Clang/LLVM ARM64 compilation,
  LLD and IPA packaging into native reusable APIs. Replace Python, shell and
  subprocess dependencies and evaluate a redistributable portable compilation
  environment. Retain the Linux pipeline as reference. Keep RxPlayer a
  lightweight separate game app and keep compiler tooling out of game IPAs.
  Measure physical-device footprint, peak memory, storage, time, thermal/battery
  impact, parallelism, incremental cache, checkpoints, cancellation and
  LiveContainer behavior before optimizing. Clearly mark estimates versus
  measured results. Do not let these phases distract from the current P0.
- **GitHub Actions security hardening (preserve).** The audit of all workflow
  files is complete. Preserve full commit-SHA action pins, disabled checkout
  credential persistence, least-privilege permissions, trusted-base handling
  for privileged maintenance workflows, and the `main` guards on the two
  manually dispatched iOS workflows. Do not weaken these protections.
- **Selectable GitHub-hosted macOS runners (complete).** Keep the existing
  GitHub-hosted runner options and defaults. Their actual Xcode builds remain
  unverified until the user initiates a GitHub Actions workflow.
- **Bitrise Build Hub (promising, inactive).** Bitrise support confirmed
  single-job ephemeral VMs, full VM destruction after each job,
  repository-scoped runners and Xcode 26.6. Its shared cache does not enforce
  GitHub branch scoping. The user considers Bitrise a promising long-term
  provider. Record the risk for future review, but do not activate a pool,
  integrate workflows or change runner settings without separate instructions.
  Preserve the completed GitHub Actions security improvements.
- **WarpBuild (discontinued).** The user confirmed it does not support personal
  GitHub accounts. Do not resume this integration investigation unless asked.
- **Unrelated outstanding device work.** The initial guest arena allocation
  correction and independent Release bridge-test investigation are documented
  in [Development status](DEVELOPMENT_STATUS.md). Continue only when additional
  relevant evidence or a related local task is available; do not undertake
  unrelated cleanup.

No CI or provider build is authorized by this task file. Future Codemagic runs
are initiated manually by the user from the dashboard; implementation tasks
must not start them.
