# RecompileX development status

## PRAGMATA kept-resource submission pressure (2026-12-30)

The compact physical log for player `e4d0deeb` reports no intrusive `[gpu-costs]` samples, about 39.8 FPS in the opening, then 0.5 FPS and eventually 0.1 FPS. Recorded batches rise to 659.6 per frame. In the interval at source line 49940, upload limits cause 3,022 submissions and 3,017 waits with 32 MiB per-batch and 64 MiB in-flight limits. Average draw commit time reaches 13.56 ms at line 62137; Metal later reports GPU out-of-memory at line 66438. These figures confirm severe submission and progress pressure but do not identify which resource owners are repeatedly retained or prove that the batch limits themselves are too small.

`Recorder::Keep(shared_ptr, bytes)` previously appended every reference and charged every call even though `Recorder::Retain` already deduplicates a shared owner within the open batch and `KeepBytes` already deduplicates its byte owner. It now uses those existing paths. This does not change per-batch or in-flight limits, submission synchronization, resource lifetime across submitted batches, upload commands or shader inputs. Opt-in `[kept-bytes]` counters report only repeated byte-bearing `Keep` calls whose owner was already counted in that open batch; they do not count independent `KeepBytes` calls that were already deduplicated.

The current source has 34 byte-bearing `Keep` call expressions across `Recorder.cpp`, `Texture.cpp`, `DepthSurface.cpp`, `GuestBufferMemory.cpp` and `MultisampleTarget.cpp`. Several are in texture upload/write-back and depth staging paths; others retain per-operation buffers or guest-memory snapshots. The recorder also reuses upload scratch owners. This makes repeated-owner accounting plausible in selected hot paths, but source callsites do not establish runtime repetition. The opt-in counter aggregates repeats and does not identify their callsite. The physical e4 log predates that counter: it reports 3,022 upload-limit submissions and 3,017 waits in one interval, then 90 submissions and 108 waits in a later interval. The latter interval also records 505.5 batches per frame, so upload-limit submissions alone do not explain the continuing batch growth.

The e4 log reports 61,000 resource builds with cumulative phase totals of 86.8 seconds in image preparation and 12.4 seconds in descriptor preparation. One build reports 1,930 textures and 246 ms in image preparation; a later one reports 1,609 textures and 54 ms in descriptor preparation. These counters show substantial resource-preparation traffic, but do not say whether a resource was a cache hit, rebuilt redundantly, or required by a new guest state. The draw report's 13.56 ms average commit and 10.18 ms average wait for queue room point to serialized command processing; they do not isolate a safe batching change. No production policy change is justified by this log alone.

Existing replay tooling can compare a saved `calls.bin`/`memory.bin` workload, but the player-side frame capture cannot produce one on iOS: `FrameRecorder::committedRanges()` implements Windows and Linux and throws on other platforms. The presence of `APS5_FRAME_CAPTURE` strings in the player binary therefore does not mean physical capture is supported. No PRAGMATA frame-capture files are available in the mounted artifacts. A host capture of the same scene would allow a repeatable driver-work comparison with the existing replay tools; it would still not measure iPhone/MoltenVK FPS. Without such a capture, the prior repeated-owner mock benchmark is not a representative graphics benchmark, and no end-to-end performance claim is made.

A deterministic recorder pressure harness exercises 4 frames of 660 draw transactions with four references to the same 8 MiB owner per transaction. Against the `e4d0deeb` Recorder implementation, the harness records 2,640 submissions and 2,640 fence waits at a 1.972 ms median; with owner reuse, its final run records 4 submissions and 4 drain waits at a 0.304 ms median. The waits include final recorder draining. This isolates byte-accounting behavior in a mock-device test and is not a real draw workload, GPU measurement, or FPS claim. Do not raise either byte limit based on these results.

The candidate kept-byte unit test and viewport/culling raster test pass under lavapipe with the Khronos validation layer 1.4.335 inserted by the loader; neither captured log contains a `VUID-` diagnostic. Lavapipe does not validate MoltenVK or Apple direct-BDA. The modified `Recorder.cpp` also compiles with Apple Clang for arm64 iOS 18.0 against the installed iPhoneOS 27.3 SDK, using the existing player compile flags; outputs are redirected to `/private/tmp` and no player target is built.

The 3D scene inversion remains separate. The e4 player bundles MoltenVK 1.4.3 from pinned source `b93bdef3e3a218a2a670c9a25f65682967ebdc85`; its negative viewport height is passed through to Metal. The existing positive/negative viewport row-order and front/back culling regression passes on lavapipe, but the physical draw's viewport and culling state remain unavailable. No global presentation flip or shader/cache-key change was made. Intrusive GPU cost sampling remains opt-in and StopReport remains enabled.

## PRAGMATA 3D orientation and throughput triage (2026-12-30)

The supplied title-screen comparison shows the 3D scene vertically inverted while menu text, prompts and credits remain upright. The compact physical-log selection does not identify the player revision and is not timestamp-aligned to the screenshot. It reports a severe throughput collapse over the run: GPU busy time rises from 11.3 to 577.5 ms/frame, idle gaps from 16.9 to 3040.7 ms/frame, and recorded batches from 8.1 to 260.7 per flip. This establishes worsening graphics/queue progress, not a causal link to the image inversion.

Upstream PR #23165 documented the same visible pattern for another title: an AGC draw writes viewport scale/offset values, including a negative Y scale, while `PA_CL_VTE_CNTL` remains zero. The older fallback discarded that transform and used a full-target viewport. RecompileX already contains the upstream fix in `State.cpp::viewportProgrammed`, its `drawCovers` check, and `InitialContextTests`; the fix is present at both `e26a5074` and current main. PR #20827's related initial-register behavior is also present: the initial `PA_CL_VTE_CNTL` is `0x43f` and the initial color masks are zero. Therefore this physical observation is not explained by the known reset-register defect if the tested player contains that source. The supplied log does not identify its source revision or show the scene draw's register values.

The current conversion maps AGC viewport scale/offset to `VkViewport` as `{xo - xs, yo - ys, 2*xs, 2*ys}`. It preserves negative Y scale as a negative viewport height. Vulkan 1.1 defines that as a Y reflection in the clip-to-framebuffer transform. The exact MoltenVK source pinned into the reference player (1.4.3, `b93bdef3e3a218a2a670c9a25f65682967ebdc85`) passes `VkViewport::height` directly into `MTLViewport::height` in `mvkMTLViewportFromVkViewport`; command encoding also copies the height unchanged. `VkFrontFace` maps to the matching Metal winding enum. These source files match the pinned revision, so the bundled source does not discard or normalize the negative height. Shader position exports have no unconditional Y negation; pixel `FragCoord` and the presentation pass use their coordinates directly. A final whole-image flip would also invert the currently upright UI.

AGC front-face and cull bits are passed directly into Vulkan raster state. Vulkan decides front-facing orientation from framebuffer-space polygon area, which changes sign under a negative viewport height. The current log provides no per-draw cull/face state, rejected-face counts or overdraw counters, so an AGC/Vulkan winding mismatch remains a testable possibility, not a confirmed source of overdraw or the FPS collapse. A viewport reflection alone does not add a render pass or increase covered pixel area.

The regression coverage exercises positive and negative viewport heights, rendered row placement, and front/back culling under both signs. `InitialContextTests` checks the AGC viewport and cull/front-face decode; `LinearTargetScissorRows` checks actual Vulkan rasterization. After confirming that the old Lima instance and guest disk were absent, I restored a persistent `recompilex-vulkan` guest with the requested ARM64, Rosetta, 4-vCPU, 6-GiB, 80-GiB sparse-disk configuration. It reuses the existing SDK, launcher, main and candidate source checkouts, and keeps two guest build trees with a shared 12-GiB ccache cap. At the end of this pass, the Mac had 93 GiB free and the guest had 71 GiB free.

Both trees ran with lavapipe (`llvmpipe`, LLVM 19.1.7) and the existing Khronos validation layer 1.4.335. Baseline `291f7fa0` passed its 9 focused tests; candidate `c3fd3e4` now passes all 11. The corrected multi-extent tests verify copied committed bytes, zero-filled holes, committed-only writeback, and subsequent use after topology changes without creating a sparse heap mirror. The original gap fixture had left its alleged hole mapped read/write; the test now protects the hole so it checks a genuinely inaccessible range. The negative/positive viewport raster, culling, GPU timing, and command-cost sampling gates pass. Both logs show validation-layer insertion and no missing-layer warning or `VUID-` diagnostics. This validates host-side behavior on lavapipe; it does not validate Apple direct-BDA or MoltenVK behavior.

The retained e26 player IPA contains `Payload/RxPlayer.app/Frameworks/libMoltenVK.dylib`. Its embedded version string is 1.4.3. The e26 build recipe pins MoltenVK source revision `b93bdef3e3a218a2a670c9a25f65682967ebdc85`; the packaged dylib exactly matches the retained build-cache dylib after the package script's `install_name_tool` ID rewrite. This verifies the reference player's MoltenVK, rather than inferring from current upstream.

`APS5_DUMP_DRAW_SLOT1` takes the exact slot-1 guest address in hexadecimal. Register dumping runs from the profiled draw capture path, so it also needs `APS5_PROFILE_DRAW=1`. A match writes `draw_slot1.regs` in the process working directory, replacing it on subsequent matches, and serializes one `shader_<code-address>.req` per distinct shader address. Those request files may contain much more data than the register file. The option disables draw-entry reuse and asynchronous draw handoff, so it belongs in a short diagnostic run separate from performance measurement. Avoid `APS5_TRACE_DRAWS`, which writes one line per draw.

The late physical sample shows rising command-processing and synchronization pressure: 2,294 draw commits and 1,218 dispatch commits in the 10-second window, 6.681 seconds held by the draw path under the GPU mutex, 658 locked GPU waits totaling 751 ms, and 260.7 recorded batches per presented frame. At the same time the reported GPU idle gaps reach 3.04 seconds per frame. These measurements point to CPU-side command processing, serialization and submission cadence as actionable performance work, but do not isolate one cause or connect it to the inverted image. The excerpt has no cutscene interval, so it cannot establish cutscene throughput. Pipeline replay completes at startup in about 2.46 seconds; it is not evidence for the later frame collapse. The current branch's source delta from e26 contains no draw translation, shader, render-pass or presentation-path change; the known differences are memory policy and recorder diagnostics. Keep the graphics and memory findings separate until same-scene evidence identifies a causal path.

The physical trace also contains `[gpu-costs]` in the late interval. `Recorder::costsCommands()` selected one frame every 30 seconds whenever GPU timing was enabled, marked each draw and dispatch to end alone, and `BoundKeptBytes()` submitted those commands separately. That diagnostic can inflate batch counts, mutex work and idle-gap averages in its sampled window; it does not account for the entire run or establish the cause of the sustained slowdown. Command-isolated cost sampling now requires `APS5_PROFILE_GPU_COSTS=1`. StopReport remains enabled, and its periodic GPU class timing remains available without forcing this extra submission pattern.

The local memory-policy adjustments were checked against `e26a5074`: the working-set reserve and response to a lower reported import budget now match that reference. Sparse copied-upload comparison also retains e26's opt-in default because it scans committed extents on the CPU. The separate `findUploaded` guard still refuses direct address reuse for entries with sparse spans, and the later bounded pressure eviction of unpinned upload copies remains. The viewport and culling test source is unchanged in this pass.

The bundled `limactl` remains at `../RecompileX-linux-env/tools/bin/limactl`, but its JSON instance list is empty. `LIMA_HOME` is unset in the process and launchd environments; the default `/Users/nickolaswoodfy/.lima`, Lima Application Support locations and searched mounted volumes contain no instance directory, `lima.yaml`, `basedisk` or `diffdisk`. The SDK, source checkouts, host-side logs and old CMake trees remain. The old guest disk and its incremental build and ccache contents were not found. Current host free space is 98 GiB. The retained environment records the old VM as ARM64 Debian 13 with 4 vCPUs, 6 GiB RAM, an 80 GiB virtual disk and a 12 GiB ccache limit. If a backup of its Lima instance directory exists, restore that directory and its matching `~/.lima/_config` intact, then start the instance with the retained `limactl`; this preserves its guest cache and Lima SSH identity. If no backup exists, an equivalent fresh guest needs an 80 GiB sparse disk capacity and a fresh ccache; the host can accommodate that virtual capacity today, with about 18 GiB remaining if the disk becomes fully allocated. No VM was recreated.

The next validation pass remains the same focused GPU test on baseline and candidate with Khronos validation, followed by a short physical capture that records the first inverted draw's effective viewport, scissor, target extent, front-face and cull mode. Capture the title/menu and a cutscene separately from any performance run. No orientation fix, shader change, player build or cache-key change was made.

## Graphics-first adjustment after physical regression (2026-12-30)

The user reports that the player at `e26a5074` progressed farther and entered gameplay with about 3 GiB available, while later memory-management changes regressed frame rate and stability. The evidence changes the priority to translation and command-processing performance, draw preparation and GPU execution, synchronization and batch waits, render passes and textures, and cutscene presentation. Memory pressure remains the second priority. The comparison does not isolate which individual policy caused the regression.

The candidate restores three defaults to their `e26a5074` behavior: sparse copied-upload comparison is opt-in because its committed-extent scan costs CPU time; the default host-import budget follows a lower reported host-heap budget only after an import allocation fails; and working-set headroom is capped at 768 MiB or one eighth of smaller limits. The change does not alter import lifetime or synchronization. It retains aggregate device-local Vulkan budget accounting, the rule that `APS5_GPU_WORKING_SET_MIB` cannot raise a nonzero reported budget, and bounded eviction of unpinned upload copies under pressure. Submission limits, shader inputs, shader-cache keys and StopReport are unchanged.

These rollbacks target plausible causes of extra scanning, copies, earlier cache churn and waits; they are not a measured explanation of the physical regression. The updated working-set host regression passes. Apple Clang compiled the six modified translation units for arm64 iOS 18.0 with the installed iPhoneOS 27.3 SDK using the existing player compile settings; object and dependency outputs are under `/private/tmp/recompilex-apple-*`. Existing C-linkage warnings remain in headers, and the focused host test passes with `working set room tests passed`.

The existing Linux validation source checkout and SDK are still present, but the bundled `limactl list` reports no Lima instance, and the guest build and ccache paths are not mounted. I did not recreate the VM. Therefore the Vulkan regression suite was not rerun for this candidate, and no baseline-versus-candidate Vulkan result or performance claim is available. Restore access to the existing guest state before treating the candidate as fully validated. The old validation logs document earlier revisions only.

Relevant upstream review found a potentially useful merged stage-aware barrier change in [PR #29410](https://github.com/boykopovar/AnyPS5/pull/29410), but synchronization changes need the unavailable validation suite before adaptation. [PR #26691](https://github.com/boykopovar/AnyPS5/pull/26691) reuses a tessellation capture buffer, but no current PRAGMATA evidence establishes that path as a bottleneck. The measured macOS series in [PR #28411](https://github.com/boykopovar/AnyPS5/pull/28411) is too broad to apply as a stack; the main reported improvement in [PR #28808](https://github.com/boykopovar/AnyPS5/pull/28808) is a Linux wait-path change that does not establish an iOS benefit. [PR #30815](https://github.com/boykopovar/AnyPS5/pull/30815) changes shader-cache format and is deferred because it invalidates caches.

No additional graphics-path optimization is claimed from source inspection alone. A trace that compares translation, submission, render-pass and presentation timings is needed to choose the next low-risk target. The focused Vulkan baseline/candidate tests must pass before another player run is recommended; physical testing is then needed to determine whether the rollback restores progress and to verify cutscenes. No player build, CI workflow, remote build, release, game upload, cache deletion or shader-cache change occurred.

## Apple iOS Recorder diagnostic correction

The physical player build at `ee678044` stopped in stage 5 because `reportKeptBytes` passed `std::size_t` and
`std::uint64_t` to one `std::max` call. The counter is now consistently `std::size_t`, matching
`Recorder::inFlightKeptBytes`; the diagnostic uses `%zu` for byte and limit counters and casts 64-bit event
counters to `unsigned long long` for `%llu`. The redundant cast at the call site was removed.

The affected translation unit compiled successfully with Apple Clang 21.0.0 for arm64 iOS 18.0, using the
installed iPhoneOS 27.3 SDK and the compile flags extracted from the existing player Ninja tree. The object and
dependency output went to `/private/tmp`; the player build tree, ccache and existing outputs were not changed.
Clang reported eight C-linkage return-type warnings from included headers and no compile errors. The other
recently added telemetry format sites were reviewed: byte counts use `%zu` with `std::size_t`, 64-bit values
passed to `%llu` are explicitly cast, and environment strings use `%s`. The previous Linux validation used an
x86-64 ABI where `std::size_t` and `std::uint64_t` share an underlying type, so template deduction did not expose
the Apple-specific mismatch.

No shader, cache key, GPU memory policy or StopReport behavior changed. No full player build was started.

## Physical PRAGMATA OOM response (2026-12-30)

This records the prior memory-policy response. The later graphics-first adjustment above supersedes its default sparse comparison, host-import admission and scaled working-set reserve; the reported physical evidence and unresolved ownership questions remain relevant.

The user-reported physical player log shows 39.9 FPS in the opening before a GPU out-of-memory failure during the
second loading transition. Metal error 8 reports `VK_ERROR_OUT_OF_DEVICE_MEMORY`; the reported GPU working set is
7,763/8,192 MiB after 92 reclamation attempts, 18 without enough room. The supplied memory lines attribute about
4,222 MiB to guest imports, 1,143 MiB to sampled textures, 771 MiB to active general buffers and 555 MiB to
storage textures. Reclamation released 1,713 MiB of copied draw inputs. The same excerpt reports 740 partly mapped
draw views refused reuse against 3,696 successful address-based draw reuses, 22,840 GPU indirect dispatches and no
CPU indirect dispatches, and 2,354 ms for saved pipeline replay. StopReport v23 is working.

The complete 61,385-line attachment was not present in the mounted checkout or validation environment, so these
figures come from the user's supplied excerpt. I could not identify owners for the active general-buffer total or
distinguish live, retired and pinned imports from that excerpt. No in-flight import lifetime or GPU synchronization
rule was weakened. Existing memory reports remain the source for category and owner detail in the next complete
trace.

The physical log's 8,192 MiB working-set limit comes from the process environment: the source reads
`APS5_GPU_WORKING_SET_MIB` with `getenv`, but the log does not identify which launcher set it. No repository
launcher assignment was found, and the current shell and launchd values are empty. Before this correction the
value replaced, and could raise, the aggregate device-local Vulkan budget. It now acts only as a cap when Vulkan
reports a nonzero aggregate; it is a fallback only when no device-local budget is reported. The supplied
`[gpu-memory]` line reports one heap at about 6.65 GiB, below the 8 GiB cap. If that is the only device-local heap,
the old override masked it; the excerpt does not show whether other device-local heaps contribute. The
budget-scaled submission reserve and separate whole-device free-memory check remain in place. The working-set
path does not subtract `ProcessMemoryLeft` a second time.

The default new guest-import allowance now follows the lower host-heap budget report immediately, rather than
waiting for `vkAllocateMemory` to fail. In the supplied trace that should make the reported 4.125 GiB available
import budget effective before the 6 GiB default is reached. An explicit `APS5_HOST_IMPORT_MIB` remains an
operator override; the existing post-allocation-failure ceiling still applies. This changes only admission for
new imports: existing imports, pins, leases and GPU synchronization are unchanged.

The 1,888 upload-limit submissions and 3,426 batch waits are generated by the recorder's existing open-batch and
in-flight kept-byte limits. The excerpt does not include those limits or the corresponding live-byte distribution,
so raising them under confirmed OOM would be unsafe. Opt-in `[kept-bytes]` telemetry now reports the effective
limits and peak open/in-flight bytes for the next physical trace. Sparse upload cache entries are now pressure-
evicted oldest-first only while unpinned and only until the requested amount is exposed; the normal idle-age
counter is untouched. Buffer-pool reclamation is credited only for bytes the pool actually returns. The supplied
excerpt has no `[sparse-refresh]` samples; existing `APS5_TRACE_BIGBUF` diagnostics report tracked, compared and
copied bytes per sparse refresh. The committed-extent comparison path remains unchanged, and its physical cost
is still unmeasured.

The matched safe selection passed 9/9 on both the clean `ee55bd38` baseline and candidate using lavapipe and
Khronos validation 1.4.335. The candidate graphics-profile test passed the changed import budget and lifetime
checks, then hit the same sparse-heap fixture failure as baseline because Lima cannot provide the guest arena.
`/dev/udmabuf` is unavailable, and lavapipe cannot validate Apple direct-BDA imports. These results do not establish
Apple GPU memory-budget behavior or direct-BDA correctness. The validation logs are
`../RecompileX-linux-env/validation-runs/baseline-ee55-focused-safe.log`,
`candidate-ee55-focused-safe.log`, `baseline-ee55-pressure-tests.log` and
`candidate-ee55-graphics-profile.log`. The Vulkan upload test confirms layer insertion and no new VUID,
unassigned or synchronization-hazard diagnostics. The device-loss path still reports once and propagates the
failure; no recovery path was added that could hide invalid device state.

The named-helper overlap scan found no matching exported-function changes. The full branch scan could not
confirm every result because several open diffs conflict with current `main`; direct review of relevant PRs #4448,
#5372, #6197 and #7642 found separate idle-import retirement/write-watch, joined-import, spanning-import and
descriptor-heap batching proposals. None changes the working-set aggregation or default import-budget decision
here. #4448's idle retirement also changes import/watch lifetime rules; the trace does not show that the 4.2 GiB
of imports is idle or unpinned, so it remains separate work. #7642 may add descriptor-ring-triggered submissions
and does not justify raising kept-byte limits under current OOM evidence.

The physical owners of active general buffers, retained/pinned import totals, texture churn, actual submission
cost and Apple device-loss behavior remain unknown. The next useful evidence is a physical run with the new
diagnostics and an accessible complete log. No frame-rate improvement is claimed; stable 30 FPS remains first,
followed by 45–60 FPS. StopReport remains enabled. No player build, CI workflow, remote build, release, game upload,
cache deletion, shader-cache change or game-data change occurred.

## Player manifest validation after incremental build

The player build at `4a9238cfbb7866b8f4445f79857fe01a6ec79316` compiled and NID-patched all 414 listed libraries, with zero failed dependencies. It stopped in stage 6, manifest generation, at `python3 tools/ios/write-ios-library-manifest.py --mode all`; `manifest.log` reported tracked source changes in `3rdparty/SDL2`.

The only path reported by the validator was `src/audio/coreaudio/SDL_coreaudio.m`. Its working-tree blob hash matched the pinned SDL2 commit, and `git diff` found no content change. `git diff-index` reported a metadata-only difference after the file's ctime changed. `validate_checkout` now uses content-aware `git diff --quiet` checks for the root and initialized submodules. Its regression fixture covers metadata-only timestamp changes and still rejects real tracked content changes.

The current original checkout has no tracked SDL2 changes and all initialized submodules remain at their pinned revisions. The local player build tree and ccache remain intact. A normal one-script retry will revisit configuration and the existing Ninja build tree incrementally, then rerun manifest and packaging; it should not recompile already current targets. No player build was started during this correction.

## Copied sparse topology transition and ccache check (2026-12-29)

This pass starts from main at `5e7508eb`. The existing `codex/pragmata-performance` branch was fast-forwarded
locally to that revision. In `PartlyMappedVertices`, after the interior hole is committed, the test now places
vertices in that newly committed extent and draws from it. The assertion expects one fresh build or a
`NotSpaceOnly` refusal and no `SpaceChanged`: the earlier multi-extent draw used copied storage, which does not
retain a reusable address-space template. The color check verifies that the new copied buffer sees the newly
committed bytes.

Verbose ccache statistics attribute every cumulative error to `Input file modified during compilation`. The
cache has no configured `log_file` or `stats_log`, and `CCACHE_LOGFILE` is unset, so the counters cannot identify
the historical input paths. The controlled baseline and candidate refreshes did not increase the error counter.
No ccache reset, cleanup, or configuration change was made. Both builds succeeded.

The existing `main` tree built and passed the selected safe baseline suite before the edit. The existing
`player-priority-candidate` tree compiled the corrected address-draw test and passed the same suite: topology,
retirement and sparse import/copy cases passed; the two `/dev/udmabuf` cases skipped. Khronos validation 1.4.335
was inserted in the candidate copied-run check without VUID, unassigned or synchronization-hazard output. The
GPU address-draw case remains compile-only because lavapipe cannot safely validate its null-address path. The
build-identifier scan is clean. No player build, shader-cache change, CI workflow, remote build, release or game
upload occurred. StopReport remains enabled.

## Sparse multi-extent regression and validation trees (2026-12-29)

This pass starts from `main` at `f565fd09`. `PartlyMappedVertices` now expects zero reuse for the four-block
registration with an interior uncommitted hole. The two single-prefix sparse cases keep their existing
feature-dependent expectations. `AddressSpaceTopology` already checks that a multi-extent topology cannot form
one direct BDA entry and that a reused single-prefix entry matches a freshly built entry, including address and
permissions.

The safe fallback copies a sparse range into a zero-filled GPU buffer. It reads only committed extents and writes
back only committed extents; `GuestMemory::Read` remains on each copied extent so pending GPU writes are settled
before CPU reads. The allocation spans from the registered start through the later of the last committed byte and
the last requested view. Widely separated extents can therefore consume GPU memory and zero-fill work proportional
to their high-water span, although guest bytes read remain proportional to committed extents. A second
`DescribeCommitted` in the copy fallback rechecks page topology after the earlier classification; removing it
would weaken that safety check. Packing extents needs explicit BDA entries and hole mappings plus GPU validation,
so no such change is justified without the missing physical trace. No new performance behavior or shader-cache
input changed in this pass. StopReport remains enabled.

The baseline was built and tested in Lima's existing `main` tree before the source edit; the candidate used the
existing `player-priority-candidate` tree. Both use the same checkout, x86-64 cross compiler and persistent ccache;
no worktree was added. The address-draw test executable compiled in both trees, but its GPU cases were not run
because lavapipe cannot safely validate their null-address path. The selected focused tests produced the same
result on baseline and candidate: four passed, while `agc_host_import_sparse` and `agc_host_import_retire_snapshot`
skipped because `/dev/udmabuf` is unavailable in Lima. The topology, copied sparse-run and retirement tests passed.
The Vulkan loader inserted Khronos validation 1.4.335 for the baseline and candidate sparse-run checks; those
logs contain no VUID, unassigned diagnostic or synchronization hazard. `vulkaninfo` selected llvmpipe. This does
not validate Apple GPU BDA behavior or establish PRAGMATA frame rate.

The targeted pre-edit overlap check found no matching exported-function changes for the two test helpers. The
broader current-main overlap scan remains inconclusive for existing unrelated comparisons.

The persistent guest ccache reports 22.1% aggregate hits across 16,906 cacheable calls and 0.5 GiB used of its
12 GiB limit. The build-identifier scan examined 2,661 identifiers and
reported no flagged values. No player build, CI workflow, remote build, release or upload was started.

The following stale validation data remains untouched. The two older worktrees each have a 1.4 GiB source tree and
2.8 GiB of linked submodule Git data: `~/Documents/Codex/2026-12-29/we-are-now-running-codex-locally/RecompileX-main-validation`
and `~/Documents/Codex/2026-12-29/we-are-now-running-codex-locally/RecompileX-linux-env/main-validation-76`.
Their combined host-side recovery estimate is about 8.4 GiB. Their Lima build trees, `~/builds/recompilex/main-76`
(about 1.6 GiB) and `~/builds/recompilex/main-pr-review` (about 755 MiB), also belong to the old snapshots.
The smaller `RecompileX-dev/.git/main-validation-source` tree (176 MiB plus 1.7 MiB worktree metadata) is the
3c4a snapshot used by `main-pr-review`. Together those three source snapshots and their two large linked submodule
stores represent about 8.6 GiB on the Mac and about 2.4 GiB inside Lima. These are cleanup candidates only;
nothing was removed. The current two-tree workflow is `main` for the pre-edit baseline and
`player-priority-candidate` for the edited source; rebuild the baseline before edits and retain its evidence.

A filename-only read of `~/RecompileX-Artifacts` found no PRAGMATA-named conversion backup, recovery file or
exported `.dylib`. That export root contains 55 unsigned RxPlayer/RxProbe IPA files; their contents were not
opened and they were not changed. LiveContainer data folders were not inspected.

## Sparse BDA hole-safety follow-up (2026-12-29)

This pass starts from current main `76a578b9`. Inspection of the BDA ABI and SPIR-V lookup confirmed that one
table entry authorizes every byte in its `[begin, end)` span. The shader lookup selects the last entry whose
`begin` is at or before the guest address, then rejects an access only when it crosses that entry's `end` or
requests a permission it lacks. It has no committed-subextent metadata, so a direct entry across sparse interior
holes would authorize those holes.

Sparse direct reuse is now restricted to one committed prefix beginning at the registered range's start. The
production BDA range constructor and its host regression use the same helper; the test verifies exact table-entry
end, device address and permissions, rejects accesses crossing the prefix boundary, detects a broad entry over a
hole, rejects multi-extent direct imports, and compares freshly constructed and reused entries for an unchanged
prefix. Reuse still requires exact committed topology, host-import serial and BDA table range identity. `AcquireRegistered`
will not resurrect a direct cached base after it becomes partially committed. Sparse multi-extent registered ranges
and sparse heap candidates now take the copied path. That path zero-fills holes and writes back only committed
extents, preserving the existing guest-memory behavior.

The candidate host topology and two sparse-run tests pass (3/3) under llvmpipe with Khronos validation 1.4.335
inserted; the log has no VUID, synchronization, unassigned or missing-layer diagnostics. The multi-extent recorder
case used the copied path because Lima cannot open `/dev/udmabuf`, so lavapipe did not exercise direct
imported-memory access or unsafe null-address GPU loads. The clean current-main `76a578b9` baseline and candidate
each pass the same three focused CTests (3/3). Logs are `../RecompileX-linux-env/validation-runs/main-76-address-hole-topology.log`
and `../RecompileX-linux-env/validation-runs/candidate-address-hole-topology-final.log`. Candidate and baseline
build-ID scans now report zero flagged IDs after repairs limited to their new validation output trees. The full
branch overlap scan remains unable to confirm older unrelated PR comparisons; the targeted helper scan found no
matching PS5 exports, and the previously requested upstream comparisons remain individually reviewed.

The iPhoneOS 27.3 SDK preflight and strict ARM64 iOS 18 syntax check for the changed host regression pass. Build
and packaging scripts pass `bash -n`. No player build, full Apple link or package was made. StopReport remains
enabled; no shader or shader-cache format changed. No performance or title-compatibility claim is made. The local
host/Vulkan preflight is complete, and the next runtime check is the physical iPhone PRAGMATA run; lavapipe cannot
replace it for direct import behavior or frame-time evidence.

## Prior final PRAGMATA preflight (2026-12-29, main at 291f7fa0)

The candidate continues from current main `291f7fa0`. Sparse address reuse retains the existing immutable address
space and batch lifetime rules. The host-only topology test now checks sorted, nonempty, in-import committed
extents, holes between extents, hole fill/move changes, shortening, overlap and ordering errors, and recorder
completion ownership. Full import identity is still checked by the existing host-import serial proof. The GPU
multi-extent draw test compiled; lavapipe did not execute its null-address path. The `agc_host_import_sparse` and
`agc_host_import_retire_snapshot` cases skip because the Lima guest cannot access `/dev/udmabuf`.

The canonical depth-plane one-layer alias still resolves to the same storage image for 2D and one-layer 2D-array
views. Vulkan tests cover `DepthSurfaceStoreBack`, depth and stencil dispatch writes, subsequent depth/stencil
tests, readback after pending stores, layered views, and rejection of a replaced or incompatible view. Those
tests pass on llvmpipe; they do not establish PRAGMATA behavior on Apple GPUs.

I reviewed the requested upstream PRs and the relevant open overlaps individually. #34320's immutable address-space
retention is already adapted in the branch; this pass adds explicit topology validation and host checks. #34376 is
merged upstream and its one-layer depth-view canonicalization is present with store-back coverage. #5609 remains
deferred because stage relocation changes serialized shader-cache data; ask before changing or publishing that
format. #5925's broad submission lookahead remains tied to its stack. #6188 needs an Apple Mach-memory read design
and ordering proof. Other directly relevant open proposals were also checked: #33946 adds broad import-change
history, #34213 expands 16-bit depth-plane synchronization, #34229 adds deferred resident copy-back, #33175 changes
sampled HTILE-clear handling, #33537 adds a broad device-mirror path, and #34383 changes multisampled depth under
multiple color targets. They are separate, larger changes and were not blindly applied. #21649 is Linux DMA-BUF
specific; #32784 is Windows-specific. The branch scanner checked 911 open PRs but could not confirm 439 comparisons;
the targeted PR patches and overlapping code paths above were manually reviewed.

The required 19-test baseline and candidate Vulkan suites both pass with one identical pipeline-cache-data skip.
The baseline verbose log contains 20 validation error callbacks (40 VUID text occurrences, including each rule's
specification reference). Ten reports flag the unsupported mesh destination stage; ten flag the same invalid
stage-mask combination. The stage-only intermediate correction exposed ten `dstAccessMask-02816` reports because
shader-read access remained paired with the draw-indirect-only stage. Both destination stage and access masks are
now conditional on mesh-shader support. The final candidate verbose log has zero validation warnings or errors
and zero VUIDs. The host import-retirement test passes on baseline and candidate, and the new address-space
topology test passes on candidate. The retirement-credit regression restores the test-local override to the
configured default after its case.

The retained evidence is in `../RecompileX-linux-env/validation-runs/`: `main-final-preflight-vulkan-verbose.log`,
`candidate-final-preflight-vulkan-clean.log`, `main-final-host-import-retire.log`,
`candidate-final-host-import-retire-clean.log`, `candidate-final-address-space-topology-clean.log`,
`candidate-final-host-import-device-skips-clean.log` and `pr-overlap-final-preflight.log`.

`APS5_PROFILE_DRAW` must be set before process startup. The next phone report will separate indirect CPU argument
read time from broad lease-finish count/time, and pipeline replay read/hash, expansion, decode/identity and Vulkan
creation totals. These are measurements, not an FPS claim. StopReport remains enabled.

Xcode 27.3 and the iPhoneOS SDK pass the repository SDK preflight. Strict iOS-target syntax checks pass for the new
host helper and the touched Vulkan flag expressions; the iOS build and packaging scripts pass shell syntax checks.
The host-only CTest target is excluded from the player configuration (`BUILD_TESTING=OFF`). No player build, full
Apple link, or IPA packaging run was made, as required. No shader source or cache format changed. The old checkout,
one-script build environment, compiled games, caches, configuration, credentials and saves remain untouched.

There is no current physical PRAGMATA trace, so no speed or compatibility claim is made. The next required
performance milestone is the physical iPhone run with profiling enabled. Lavapipe still cannot validate the GPU
null-address/hole behavior, and a full Apple link/package remains unverified without a player build. Stable 30 FPS
remains the first target, followed by 45–60 FPS.

## Local Mac mini Linux Vulkan environment (2026-12-29)

The separate `RecompileX-dev` checkout is on `codex/pragmata-performance`; its latest validated candidate follows main
`291f7fa0`. The original
`~/RecompileX`, its `recompilex-build.sh`, and the host's existing configuration, credentials, game data and caches
were left alone. A persistent Debian 13 ARM64 Lima VM uses Apple's native Virtualization backend with Rosetta for
x86-64 Linux binaries. It has 4 vCPUs, 6 GiB RAM and an 80 GiB virtual disk. The host has 101 GiB free after setup;
the guest retains about 72 GiB free. Ccache is persistent on the guest disk with a 12 GiB limit, and build trees
remain there for incremental reuse. The VM mounts only the development checkout and this environment directory.

Recursive submodules match the checkout's recorded pins. LLVM and QuickJS test262 remain absent because the
repository marks them optional. The cross compiler targets `x86_64-linux-gnu`. The checked-out Vulkan-Headers
reports `VK_HEADER_VERSION 335`; the x86-64 Khronos validation layer is SDK 1.4.335.0, and the lavapipe ICD
reports llvmpipe on Vulkan 1.4.354. The Vulkan loader inserted the Khronos layer in the focused run.

The clean Release baseline built `libs`, `agc_driver_recorder_tests` and `agc_compute_pipeline_replay_tests`.
The focused run then reported 19 selected tests, 18 passed and one skipped. The skip was
`agc_driver_pipeline_journal_cache_switches`: llvmpipe produced only the pipeline-cache header, so the test had
no cache data to reload. The run log is `RecompileX-linux-env/validation-runs/main-focused-ctest.log`; it contains
no VUID, synchronization-hazard or `UNASSIGNED-` diagnostics. Lavapipe cannot open `/dev/udmabuf` in this guest,
so host imports use comparison or copies. Address-draw GPU cases were not run because the repository documents
their null-address behavior as unsafe on lavapipe.

At this revision, direct views spanning imports already have reuse, depth storage already reuses exact full keys,
settled imported indirect ranges already avoid the broader lease finish, and realtime scheduling remains opt-in.
The regression suite covered depth reuse, indirect read ordering, pipeline replay and the thread-priority default.
Sparse multi-extent reuse, cross-key depth allocation sharing and decoded-module replay caching remain unimplemented
because each needs additional ownership, ordering or workload evidence. No current physical PRAGMATA StopReport
or same-scene trace was available, so this validation establishes neither title compatibility nor a frame-rate
gain. Stable 30 FPS remains the first performance target, followed by 45–60 FPS. StopReport stays enabled.
No player build, CI workflow, remote build, release or game upload was started.

## Performance branch update (2026-12-29)

The only runtime change in this pass removes `APS5_REALTIME_AFTER_SLOW_WINDOWS` from `RxDrawThreads::apply` in
`Player.mm`. The policy remains disabled by default and can still be selected explicitly through the environment.
StopReport was left enabled and unchanged; its installer continues to enable memory, exit and pipeline-build-start
diagnostics. No player binary was built.

The baseline and candidate regression runs selected the same 19 CTests: 18 passed and the pipeline-cache-data test
skipped in both. The Khronos layer was inserted 104 times in each run; neither run logged a missing layer, VUID,
synchronization hazard or `UNASSIGNED-` diagnostic. The candidate build compiled the libraries and focused AGC test
targets, but it does not compile the Apple-only `Player.mm` change. No player binary was built. The source diff
contains only the removed environment assignment. The baseline log is
`RecompileX-linux-env/validation-runs/main-focused-ctest.log`; the candidate log is
`RecompileX-linux-env/validation-runs/player-priority-candidate-ctest.log`.

Sparse address reuse, cross-key depth allocation sharing, indirect synchronization and saved pipeline replay were
not changed. Open upstream proposals overlap those implementation areas: #34320 touches address-space reuse,
#34376 touches layered depth storage, and #5609, #5925 and #6188 touch draw or pipeline paths. The full branch
overlap scan also has unresolved older PR comparisons; the focused `RxDrawThreads::apply` check found no matching
upstream export. Reconcile those proposals before editing their overlapping files.

The candidate needed a broad build because generated objects are not reusable across CMake trees. It completed in a
separate persistent guest directory using the existing ccache; the main build and cache were preserved. The full
guest build-ID scan now passes. No result here measures PRAGMATA performance. Lavapipe still cannot validate the
null-address draw cases or substitute for a device trace; `/dev/udmabuf` is also unavailable in this guest. Stable
30 FPS remains the first target, followed by 45–60 FPS.

## Source review after `f42273424e963b645f59e37492ccfaee95ad8d52`

P0 remains PRAGMATA rendering performance, with stable 30 FPS as the first target. The user reports the latest title
screen at 2–4 FPS; the source review did not include a new StopReport capture or comparable frame trace. No new rate,
transfer, replay-time or timestamp measurement is claimed here.

The address-space implementation already reuses direct views that span imports. It accepts a sparse cut only when
one committed range covers the exposed in-place prefix; a sparse region with multiple committed extents is refused.
The refusal label combines sparse and cut cases and cannot identify the exact check for each counted draw. Widening
reuse safely requires one BDA range per committed extent, a safe representation for every intervening hole, and
revalidation of both range topology and import identity. `collectUnbacked` only materializes bounded gaps, so removing
the existing rejection without changing range construction could expose unmapped guest memory. No source change was
made.

`layeredDepthStorage` already memoizes allocations by a key including device, base address, dimensions, layer range,
format, tiling and layout fields. Sharing between distinct keys has no source-backed ownership or synchronization
proof yet. Indirect draws already avoid CPU record reads when imported arguments are proven settled; unresolved GPU
writers select the GPU path when possible, while ordered fallbacks remain for pending writes or unavailable imports.
The 2 MiB range reported unchanged in one device interval cannot be identified from source alone.

Pipeline replay rereads, hashes, expands and decodes serialized modules for each use before finding or creating the
Vulkan pipeline. The historical 47.1-second figure includes both module work and pipeline creation. A bounded decoded
module cache may reduce repeated CPU work but also keeps data resident during replay; profile those phases before
implementing it. The experimental thread-priority policy is disabled by default. The referenced StopReport v24 handoff
was not included in this checkout.

At the time of this source review, the host had no visible Vulkan device, ICD, validation layer or initialized
Vulkan-Headers submodule. The local environment described above supersedes that setup limitation. A current
same-scene StopReport trace is still needed before making a performance claim or widening the guarded runtime paths.

## PRAGMATA after the third December 28 pass: the first scene runs out of memory

The log of `0de32fdd` shows 30 to 40 pictures per second for the first 30 seconds, 5.3 to 5.4 in the title (4.9
before) and then a new game. The first scene never settles: 27 pictures in its first 10 seconds, 1 to 3
later. The log ends after 600 seconds without an error, with 100 MB free on the phone.

**What the log showed**

- *First scene.* Each large draw uses a table of 1,600 to 1,900 textures. The GPU may hold 7,424 MiB and the
  scene needs about 0.5 GB more, so textures are released and made again without end: up to 4,400 in 10 seconds,
  42,000 in all.
- 520 to 640 MiB of that memory are plain buffers that never shrink after the title. The only cache without
  any release is that of copied draw inputs, which may grow to 1 GiB for each of its two kinds.
- 208 to 274 MiB are copies of one growing depth array, one copy for each number of layers. Idle copies were
  given back after 8 pictures, which is more than a minute in this scene.
- *Title.* Address-based draws were still built anew, 690 per 10 seconds at 2.2 ms. Their views do cross two
  imports, but the ranges are only partly mapped, which the previous change refused.
- Of the 25,480 misses of compute dispatches in the resource cache, 17,150 have the key of an earlier build that
  was not kept, because it uses the address table.
- The packet and the commit thread run at 1.45 to 1.8 GHz, with a quarter of their time on fast cores.

**Changes** (none touches the shader recompiler, so saved shaders stay valid)

- Address-based draws with partly mapped ranges keep their resources for reuse. The mapped length is checked
  again before each reuse.
- Read-only address-based dispatches are reused like draws (`APS5_NO_ADDRESS_DISPATCH_REUSE`). Each use in
  flight has its own fault record and holds the address space until its batch completes.
- On iOS a reuse no longer waits for GPU writes over captured ranges or compares them. A new build does
  neither: both read the live memory.
- Copied draw inputs that no recent batch used are the first thing released when the GPU working set is short,
  the oldest first (`APS5_KEEP_IDLE_DRAW_COPIES`). `[draw-copies]` reports it.
- When memory is short, storage images and depth copies also count as idle after 128 submissions, once the
  picture that used them is over (`APS5_IDLE_IMAGES_BY_PRESENTS`).
- *Trial, only with the diagnostics on:* after four windows in a row below 15 pictures per second the packet and
  the commit thread get a time-constraint policy once (`APS5_REALTIME_AFTER_SLOW_WINDOWS`). `[thread-priority]`
  marks the moment, so clock and rate can be compared before and after.

**Validation** on Linux with lavapipe. The 62 driver test programs match the previous results in
three modes, and the tests of address-based work, depth copies and cache budgets pass. New tests cover a partly
mapped vertex heap, repeated, moved and chained address-based dispatches, one fault report per use, dispatches
after changed allocations, and each new release. The changed files pass a syntax check against iOS headers. Nothing
was measured on the phone. That the buffers which never shrink are copied draw inputs is inferred from the
code; the next log shows it.

## PRAGMATA after the second December 28 pass: the opening is fast, the title waits on itself

The log of `af17a33b` is a warm start: 550 stored pipelines were rebuilt in 0.8 s. The opening shows 30 to
38 pictures per second for its first 30 seconds, then 10 to 26. The title screen stays at 4 to 5.

**What the log showed**

- *End of the second loading screen.* Nothing is loaded that could be loaded once. The title's own scene
  starts to render behind the loading picture: from about 15 draws per picture to over 100, and from 25 to 70 ms of GPU
  time. It never stops after that, so the title screen has the same rate.
- *Title.* The GPU is idle for two thirds of a picture. The packet thread runs 21 % of the time, the commit
  thread 35 %, the compute queue 46 %. The rest is waiting for each other. In 10 seconds the packet
  thread waits 2.6 s for queued draws to be committed, 1.4 s for room in the queue, 2.0 s for results of
  the GPU and 1.4 s for the compute queue.
- The commit thread spends 2.1 of 5.6 seconds on 1,664 address-based draws at 1.3 ms each; a reused draw
  takes 0.17 ms. All were refused because a buffer view crosses the edge of two imports, bound in place.
- Checking the memory of a compute dispatch that was resolved ahead takes 0.5 ms, more than resolving it.
- The changes of `af17a33b` worked: buffer fills take 24 ms per 10 seconds on the packet thread (1,103
  before), `COPY_DATA` no longer shows up, evicted storage images write back 8 MiB (1,611 before), and
  `[gputime]` names programs again.

**Changes** (none touches the shader recompiler, so saved shaders stay valid)

- Address-based draws whose view crosses two imports keep their resources for reuse when every extra part is
  bound in place. The parts are checked like the ranges of a reused compute dispatch
  (`APS5_NO_SPANNING_VIEW_REUSE`).
- Memory captured ahead is checked in merged spans of up to 64 KiB when nothing is pending there, instead
  of one query and one flush per captured word range (`APS5_CHECK_CAPTURES_APART`).
- The player queues up to 96 draws between the packet and the commit thread instead of 32.
- `[guestmem]` times one access in 16. Reading the clock twice for each access took about a tenth of the
  compute queue's time while the diagnostics are on.

**Validation** on Linux with lavapipe. The 62 driver test programs match the previous results in three
modes. A new case draws with a vertex view across two import pieces, changes both sides, frees and maps
the memory again, and fails without the change. The tests of address-based draws and passes, which crash on
lavapipe because it does not guard loads through a null address, ran for the first time here with a
local helper that answers such loads with zero: all 15 pass, including the mode that rebuilds every served
draw and compares it. 70 more variants of address tables, captures and linked code pass. Nothing ran on an
Apple GPU.

## PRAGMATA after the first run of the December 28 pass: causes found, fixes awaiting a player build

The log of `a8277875` is the first run after the shader recompiler changed: 0 of 8,174 shaders came from
the disk cache and 7,979 were written. Six preparation threads used 15 to 23 seconds of processor time in
every 10 seconds through the whole opening. The phone lowered its processor clock from about 4 GHz to
1.3 to 1.5 GHz, and the GPU clock fell too: one small dispatch went from 3.3 ms to 12.8 ms. That is the
cause of 10 to 14 pictures per second where 30 had been seen; the second run is the one to compare. No
player was built after this change, and nothing below was measured on the phone.

**What the log showed**

- *Second loading screen.* 100 releases of the texture caches, each asking for 4,096 MiB, dropped about
  10,000 textures. Each large pipeline build caused one while less than 1,536 MiB were free on the phone.
- *Title screen*, 4.7 to 4.9 pictures per second (2.6 to 3.6 the day before), about 210 ms per picture.
  The GPU is busy for 71 to 73 ms, so it alone caps the title near 14 pictures per second. The entry
  below was wrong to say that GPU time does not limit the picture rate.
- The packet thread waits about 25 ms per picture for the GPU mutex just to read the inputs of buffer
  fills, about 7 ms in `COPY_DATA`, 26 ms for indirect arguments and 32 ms for the async compute queue.
- One of the three 3840x2160 display images was evicted in every picture and made again: the cache only
  protected images used in this or the last present, and a title with three display images uses each in
  every third.
- `[gputime]` had no program times after the first 10 seconds. The rule that detects empty stamps fired
  on 463 short batches whose ranges covered 198 of 211 ms.

**Changes** (none touches the shader recompiler, so saved shaders stay valid)

- Shader preparation runs on one thread while the title shows under 45 pictures a second on a device with
  a memory limit. Shaders the title waits for still start at once (`APS5_PREPARE_AT_FULL_SPEED`).
- Before a large pipeline build only textures that no present used lately are dropped, at most once a
  second. Everything goes only under 512 MiB or after a real refusal (`APS5_RELEASE_ALL_BEFORE_PIPELINES`).
- Storage images used within three presents stay cached while there is room.
- Storage image write-backs retile straight into title memory that is imported as device memory, without
  a scratch buffer and a second copy (`APS5_NO_IMPORT_RETILE`).
- Fill inputs are read without the GPU mutex (`APS5_LOCKED_FILL_INPUTS`). A `COPY_DATA` of an immediate or
  of the GPU clock is queued behind the draws like a label (`APS5_NO_QUEUED_COPY_DATA`).
- The empty-stamp rule also needs ranges under a quarter of the batch time. `[rescache]` now separates
  views across imports that had to be copied from those bound in place.

**Validation** on Linux with lavapipe: 108 registered tests of fills, `COPY_DATA`, labels, shader
preparation, storage images, the pipeline journal and write-backs passed, one was skipped and one is not
built by default. The preparation tests also ran with the throttle forced on; only the ones that wait for
every worker at once stopped, as they must. The write-back test ran with host imports treated as device
memory. The 62 driver test programs gave the same results as before the change in three modes. The other
programs of the full regression were not repeated. Nothing ran on an Apple GPU.

## PRAGMATA performance pass of December 28: source changes awaiting a player build

One pass over the paths that hold PRAGMATA back, with the user's approval to discard the saved
shaders once. The shader recompiler changed, so every translated shader is rebuilt at its first use.
Game libraries, object caches and saves are untouched. StopReport stays on. No player was built and no
workflow was started. None of the numbers below were measured on the phone after the change.

**What the last device log showed.** On the title screen the packet thread was busy for about 8.5 of
10 seconds and the thread that commits draws for about 7, while the GPU worked 35 to 45 ms per
picture: the processor and the waits between the two are the limit there. In the first gameplay scene
one draw samples a table of about 1,600 textures. The sampled cache held 1,500 to 1,750 entries, and
3,000 textures were evicted and 3,000 made in every 10 seconds while no picture was finished. Dropping
the least recently used texture for each new one removes exactly the one the table needs next, so one
missing texture made the whole table again, at up to 10 seconds for one draw.

**Changes**

- *Texture memory.* When the GPU runs out of room, sampled textures no present used lately still go
  first. Then the ones idle for longer than twice their longest gap between uses go, then the ones
  whose next use is farthest by that gap. A texture made again after an eviction keeps its history. In
  a model of the scene (1,600 textures in a table, 240 beside it, room for 1,700) 1,260 textures are
  made over eight frames instead of 14,720. The `[texture-cache]` line counts textures made again.
- *Indirect mesh draws.* `MeshArguments.comp` translates every record of a draw, applies the draw
  count, and hands base vertex, start instance and draw index to the mesh shader through the record's
  argument block. One program serves all records, and the records are no longer read on the processor
  or drained for. Programs the scheme cannot serve keep the old path.
- *DISPATCH_INDIRECT* on queue 0 is queued behind the draws ahead of it instead of draining them.
- *Address space of shaders.* An allocation change replaces the ranges the change log names instead
  of rebuilding the whole space, and threads that need the same space share one build.
- *Address-based draws* skip the program headers, which lie outside GPU memory, when they decide
  whether a build can be reused. A new `[rescache]` line names the reason of every refusal.
- *Timestamps.* Batches share at most ten query pools instead of owning one each, so MoltenVK
  allocates a bounded number of counter buffers.
- *Caches.* The player keeps 192 MiB of resource plans and 96 MiB of results, halved while less than
  768 MiB are left to the process. A half full dispatch cache only admits a dispatch at its second
  sight. The draw cache gives memory back while it brings no hits. A record's changed user word is
  forwarded to the shader instead of rebuilding its stage.
- *Bug fixes.* Mesh draws read a 16-bit index buffer that starts between two dwords one index off.
  Two rules of the commits since 81db2bb went too far: an array image was dropped as soon as a larger
  one of the same memory appeared, even if the frame still used both, and an indirect draw could read
  its records on the processor while a shader was still storing them through an address. Arrays used in
  this or the last present now stay while there is room, and such draws take their records on the GPU.

**Validation** on Linux with lavapipe: see the commit message of this change for the test runs. The
execution test of the mesh records needs subgroups of 32 lanes, which lavapipe does not have; it passed
there on a local build limited to 8 threads per group, in all three modes (processor path, settled
records, records resolved on the GPU). It has not run on an Apple GPU.

**Not done.** Render targets of different shapes that share memory are still copied through guest
memory when one follows the other; the log names 150 GB of such copies in one session. That is GPU
time, which does not limit the picture rate yet.

## PRAGMATA graphics performance follow-up at 788c62e (historical)

**Current P0:** improve PRAGMATA rendering performance while preserving shader caches, converted game libraries, saves, StopReport, and existing Dreaming Sarah/Mortal Kombat behavior.

The latest physical report after `bcfb880e` shows the memory-reclamation correction holding: zero working-set GPU completion waits and a peak reported working set of 6,643 MiB. The title screen remains at about 2–5 FPS. One interval reports 12,648 MiB of direct storage-image uploads and 12,519 MiB of partial write-backs; GPU time averages 43.7 ms busy and 208.5 ms idle per frame. The user also reports 38 remaining MoltenVK timestamp-allocation errors. These are interval/cumulative traffic reports as labeled by the source, not simultaneous memory usage.

Source review confirms that storage images are cached by a device/surface key and that refresh skips transfers when epoch, write-stamp, pending-write and content proofs establish unchanged data. A refresh reaches upload for changed guest blocks or changed DCC keys; partial write-back preserves pending GPU results when guest-visible bytes or overlapping resources need them. The direct upload route can detile from a Vulkan host import on the GPU, and the direct write-back path can retile to that import; these counters do not by themselves prove CPU readback or redundant transfer. No safe change can skip them without evidence that the guest-visible write or changed input is unnecessary. The physical trace lacks cache create/hit/eviction totals and upload-reason breakdown, so the reported traffic is not yet attributed to cache churn versus real guest writes.

Draw-recipe reuse is similarly gated: the stored recipe is only built for eligible direct draws with reusable, non-space-reuse resources and a current proof; the lookup is only attempted after a draw-cache hit. Mesh indirect draws do not use this direct-draw recipe path. Existing `[recipe] draw` telemetry distinguishes no-recipe, device, template, target, and recordability misses and reports attachments/restarts. The zero-hit count alone does not identify which gate dominates.

The GPU mesh argument compute shader reads one guest record address and writes one translated argument record; driver admission currently requires a single indirect mesh record. Safe multi-record GPU processing therefore needs a per-record shader/argument ABI and embedded SPIR-V update, which changes pipeline-cache input. No such change was made because it would invalidate the device shader cache and requires the user's approval. Existing conservative CPU handling remains.

The 38 MoltenVK messages cannot be mapped to the retry path without the exact warning text and the paired `[gpu-query-pools]` create-success/failure/deferred line. The retry code only observes `vkCreateQueryPool` return values; it cannot catch MoltenVK fallback after a successful Vulkan call.

The draw interval profile omitted `imageResolveUs` from its resource-phase reset. The resource-phase totals now share a tested `Reset()` method so image-resolution time is cleared with bindings, upload, descriptor, and other time. This corrects reporting only; it does not reduce rendering work.

The latest physical report after revision 70f840c7 measured 36.1 FPS in the opening, 3–6 FPS at the title screen, and about 0.1–1.5 FPS during gameplay. One interval reported 19,358 MiB cumulatively reclaimed over 152 GPU completion waits. This sum is cumulative work, not simultaneous memory use. The same report listed 4,037 MiB of guest memory imports, 338 MiB of detached images, 9,982 ms attributed to resource binding in a nominal 10-second interval, and 276 MoltenVK timestamp allocation failures with emulated fallback. StopReport remains enabled.

Source review found the emergency low-process-memory check was bypassing the normal cooldown and calling BufferPool::ReleaseRetained() with no target, which fully trims reusable buffer and image pools. It now has a one-second per-pressure-episode gate (emergency threshold 768 MiB; rearm above 1 GiB) and when there is no measured GPU deficit, requests the existing 64 MiB margin; with a measured deficit it requests that deficit plus the same margin. The new targeted overload evicts oldest free, non-slab allocations first, at most 64 slots and no more than a further 64 MiB beyond its target; active allocations and reusable slabs remain untouched. If a measured GPU shortage persists after that release, WorkingSetRoom may invoke the callback again after its required GPU completion. The critical idle trim path also returns at most 64 MiB of retained buffers per pass. A real Vulkan working-set deficit still requests enough release for the measured shortage and can use the existing queue-safe completion path if pressure remains. These changes target idle-pool churn; they do not remove required GPU waits or establish a frame-rate improvement.

The 9,982 ms number is not just vkCmdBindDescriptorSets. ShaderResources stage A accounts for content-key/address/descriptor planning; stage B performs deferred sampled/storage image resolution and image-table lookups. Draw reporting now separates resource plan, image resolution, upload, descriptor work, and remaining work. This is an instrumentation clarification, not a suppression of descriptor commands. The next same-scene trace can identify whether planning, image lookup/allocation, uploads, or descriptor updates dominate.

GuestBufferMemory records both current tracked live bytes and process-lifetime successful-import bytes. The user-reported 4,037 MiB cannot be classified as simultaneous live memory without the exact source log field. Detached image diagnostics already expose byte totals and ownership/last-present information. Images still held by recording or in-flight commands cannot safely be released just because they appear detached from a cache; the existing recorder lifetime and completion rules remain in force. The earlier array-image supersession correction continues to retire clean smaller arrays when a larger compatible array replaces them.

The application retry path sees failures returned directly by vkCreateQueryPool; it cannot catch an internal MoltenVK allocation fallback that occurs after the Vulkan call succeeds. The periodic gpu-query-pools report now distinguishes application-visible query-pool create successes, failures, and requests deferred by retry backoff; it is emitted with the existing draw/barrier diagnostics even if timestamp reads did not complete. Timestamp pool capacity and detailed sampling limits are unchanged. The exact MoltenVK warning path and whether its fallback is caused by this application's query demand still require a physical trace. This instrumentation does not change guest shaders, shader-cache inputs, or runtime rendering.

The existing indirect-draw path remains conservative. Imported argument and count ranges proven to have no pending GPU writer already skip the broad completion wait. CPU-side record handling remains for unresolved or pending writes and mesh cases whose current single-record shader argument ABI cannot safely represent multi-record indirect draws. No unsafe bypass was added. The current counters should be compared with the next physical trace before changing this path further.

Focused WorkingSetRoom tests pass with strict GCC warnings and ASan/UBSan (LeakSanitizer disabled in this sandbox). A source-fragment harness checks the bounded LRU release algorithm. Full AGC/Vulkan integration compilation, same-GPU validation-layer comparisons, and physical performance measurements are unavailable here. No shader-cache input, player, game library, save, or game data changed. No build was started. Dreaming Sarah and Mortal Kombat's prior 60 FPS compatibility is preserved in source but not re-measured by these changes.

## Earlier PRAGMATA graphics performance baseline (historical)

The user-reported baseline for one PRAGMATA reporting interval was 14.9 GiB
cumulative reclamation, 220 working-set rounds and 217 GPU completion waits.
This is not a peak or simultaneous-memory measurement. CPU-side indirect mesh
draws, repeated graphics binding cost, duplicate resources and GPU timestamp
allocation failures were also reported. StopReport must remain enabled.

At source revision `81db2bb275305c69782d7cc6abde750a32cf583e`, the working-set
controller could schedule another full GPU completion shortly after a wait
freed enough memory. Source changes now impose a 100 ms starting cooldown with
exponential growth up to 1.6 s while use remains close to the existing limit;
when usage becomes comfortably lower, normal polling resumes. Existing limits,
release order and required synchronization barriers are retained.

Timestamp-pool allocation failure now backs off from 100 ms to a 3.2 s maximum,
limits retries to once per batch and emits rate-limited failure diagnostics.
A fixed-size descriptor memo suppresses only repeated exact binds within the
same command-state lifetime and is cleared on invalidation or layout changes.
This targets redundant Vulkan binding calls; it does not prove or remove
duplicate resource allocations.

Multi-record indirect mesh draws remain unchanged. The current mesh argument
shader/ABI consumes one record address, so safe GPU multi-draw support needs a
per-record argument design and dedicated shader correctness validation. No
guest shader source, shader cache key or cache directory was changed. The
storage-image visibility synchronization before CPU-reading pending indirect
arguments remains in place.

The focused WorkingSetRoom, timestamp-retry and descriptor-memo tests each
passed with GCC `-Wall -Wextra -Wconversion -Wsign-conversion -Werror` and
ASan/UBSan (LeakSanitizer disabled). WorkingSetRoom was compiled with a temporary
type-only Vulkan header shim; that verifies its tested logic but not Vulkan SDK
integration. The complete repository suite, AGC build, Vulkan validation-layer
suite, GPU trace comparison and device measurements were unavailable in this
workspace. No claim of reduced PRAGMATA GPU waits, improved frame rate or
preserved 60 FPS compatibility can be made until the same scene and report are
measured on a player build. StopReport remains enabled.

### Player compile error correction — source-only

Review of the failed player build at `a7ef98ef` confirmed that
`Context::tracked` takes a `TrackedFunction<T>` member pointer, but
`DeviceFunctions::cmdBindDescriptorSets` is a plain
`PFN_vkCmdBindDescriptorSets`. `CommandState::BindDescriptorSet` now calls
`Context::Resolved` for this entry point. An audit of the other modified
`context.tracked` calls found their members declared as `TrackedFunction`;
modified descriptor binds in Draw and ShaderResources use `Resolved`.

Focused host checks remain green, but they do not compile Recorder.cpp against
the full Vulkan/AGC build. Apple-targeted compilation is still required. No
build or workflow was started.

### PRAGMATA graphics follow-up at 3de26b8e — source-only, unbuilt

The WorkingSetRoom cooldown has a throttled emergency check: while the cooldown is active, process-available memory is sampled at most every 50 ms, and availability at or below 768 MiB bypasses the delay. This pass now requests the existing 64 MiB idle-release target when Vulkan reports no working-set shortage or GPU telemetry is unavailable. Missing/unsupported process-memory measurements do not activate it. If GPU budget remains short, cleanup uses the existing cache-release and queue-safe deferred-retirement path.

Descriptor set memoization now honors `CommandState::Begin(..., suppress)`; suppression-off binds every non-null set and invalidates the bind point's memo to prevent stale reuse if suppression later resumes. The direct graphics-bind audit found untracked binds only on fallback paths where no recording CommandState is available. Begin, invalidation, secondary-command execution and layout changes reset the memo.

Indirect count and argument ranges are checked separately. When both ranges are imported and have no pending writes, CPU record interpretation skips the global `FinishLeaseWrites` completion. Other paths retain their existing synchronization. This removes a redundant wait, while CPU record/count reads needed for conservative mesh handling remain.

When a larger array image is created for the same validated base and storage layout, clean smaller cached array images are retired immediately rather than waiting for the total cache to exceed budget. Dirty entries are preserved, and in-flight resources remain recorder-owned until safe completion. This targets superseded storage-array shadow allocations; distinct cropped depth shadows are not shared because recorded commands can still reference each image.

Four focused tests exercise these conditions, including emergency idle release when the GPU budget is comfortable; the existing GPU timestamp retry regression also passed. No guest shader, shader-cache identity, cache directory, player, compiled game library, save, or game data changed. The focused host tests have no physical GPU validation in this workspace. No player build was started; StopReport remains required. Dreaming Sarah and Mortal Kombat performance remains un-revalidated.

**Historical P0 at 3de26b8e: reduce PRAGMATA graphics memory churn and CPU/GPU synchronization without changing shader-cache inputs**

## Preview 4 physical milestone and current objectives

On December 23, 2026, the user reports that PRAGMATA (PPSA02530) completed
native ARM64 conversion, linking, packaging and automatic installation on a
foldable iPhone Duo with an A20 Pro, iOS 27.3 and LiveContainer. After signing,
it appeared as Ready in the RecompileX library. A subsequent launch loaded the
native game library, initialized the guest memory arena and reached the game
entry point. Startup then stopped at an unresolved translated branch. This is
not gameplay acceptance.

**Cause found and fixed in source, host-tested; not yet built.** The failed
transfer (module offset `0x580c7fd` to `0x400010`) is `_start`'s direct call to
the C runtime's static-constructor runner. Dreaming Sarah and Mortal Kombat
make the same call at the same offset in `_start`. The runner has no unwind
entry, and function discovery dropped it because an earlier found target was
given a guessed extent that covered it. `DiscoverEntries` now recovers direct
transfer targets and code pointers that the function table lacks into separate
`Entries<NNNN>.cpp` files with their own lookup. Details are in
[the recompiler notes](RECOMPILER.md#pragmata-startup-blocker-a-function-hidden-by-a-guessed-extent).
What covers the runner in PRAGMATA itself (a call to an absent weak function or
a leftover unwind entry) is not established; both are handled.

Evidence on Linux:

- All 26 recompiler tests pass, with the new `rx_entries` and
  `rx_entries_split` (800 runs each against the native code). The translator at
  `5535a684` stops on `rx_entries` with the same message as PRAGMATA, 16 bytes
  past the image-base stand-in.
- With one call in a copy of Dreaming Sarah redirected to the image base, the
  old translator loses `0x400010` and the new one recovers it. For the original
  and the copy, with fixed and size-based parts, every existing translated file
  is byte-identical and only `Entries0000.cpp` is added.
- Complete host conversions of that copy, with PRAGMATA's `-O0` compact
  configuration forced for every unit: the converter at `5535a684` filled an
  empty cache with 24 objects; the new converter then reported 24 verified hits
  and 2 misses (`Entries0000.cpp`, 8,196 bytes, and the image assembly) and
  compiled them in 1.2 s. The old objects were unchanged, and the resulting
  `Game.dylib` is byte-identical to one the new converter built with no cache.
- The same runs exposed an out-of-range read in the converter's cache preflight
  since `260428e0`: it looked up a source name for the image assembly, which
  the source list does not hold. It crashed the host converter once and could
  crash RxProbe before compilation. Fixed, and checked with container
  assertions enabled.
- `tools/ios/probe/test-host.sh` passes.

No cache-key input (`rx` headers, compiler, arguments, translated files) changed
since the physically tested converter `405ab803`. The runtime library is
unchanged for this fix: the player base's `librx_runtime.dylib` already keeps
several lookups. Not verified: PRAGMATA's own file, an Apple build and the
phone.

**First phone run of the fix (December 23, 2026, 21:46 PST, user screenshot).**
The user's local build of `159b9f02` (RxProbe IPA `c2c61355…0ac4`, checked
against its manifest) compiled only 2 of 840 units; the compile stage took
28.6 s. It then stopped at the link inputs, because the chosen base IPA already
held the 1,189,381,848-byte PRAGMATA library and `WriteLinkInputs` still read
the base with the general 1 GiB member limit. It now uses the game artifact
limit; the new link-input test fails with the same message without the change.
No build is needed to continue: a base IPA without PRAGMATA avoids the check.
Startup with the recovered functions was tested in the next run.

**Second phone run (December 23, 2026, user logs).** With a base IPA without
PRAGMATA the conversion completed: 839 verified cache hits, only `Image.s`
compiled, and a 1,189,995,672-byte library. PRAGMATA passed the former
`0x400010` stop. It mapped 0x1b1c000 bytes of direct memory at `0x7048000000`,
started a thread and opened `/app0/natives/PS5/runtime.args`. It then stopped on
its main thread with "fixed mapping is outside the guest address space arena".
The arena was `0x200000000`-`0x7807d68000`; the host's space ends at
`0x7fc7d68000`.

The message has no address, so the cause is not established. The call is a fixed
map (a fixed reserve returns `EINVAL` instead) whose range starts below the
arena or reaches past its end. Two readings fit: a hard-coded address that an
iPhone cannot provide, or a map over the guest's own stack, which lies outside
the arena on Apple. They need different fixes, so none was made.

**Player regression and revert.** `c6b2ea39` added a stop report and a memory log
setting to the player. The user's build of it (RxProbe IPA of that revision,
player `1f257e6f...55ff`) closes when opened in LiveContainer, with two different
base IPAs and without a crash log or `player.log`. The IPA used before opens.
This entry first named its player as `36f5f9f9...5d45`; that was wrong, see
"Players linked with SDK 27" below. A comparison of `1f257e6f` and `36f5f9f9`
found no difference in load commands, segment layout or
dependencies, valid fixups, selectors and strings, and no changed launch code
apart from the second settings row, whose machine code matches its source. The
update step replaces only the player and its marker. The change is reverted; an
RxProbe built from `c6b2ea39` must not be used for **7. Convert Game** or
**8. Update RecompileX**, because both install that player.

**Players linked with SDK 27 close at launch (December 24, 2026, user report).**
The player built on the Mac mini at `59d9ef08` also closes when opened, with no
log. The crash report of December 24, 00:24, names the player that works by its
UUID: `70ada313...`, from the Preview 3 build, linked with SDK 26.5. Every player
that closed was linked with SDK 27.3 (`1f257e6f`, `6db9489e`). `36f5f9f9` has the
same SDK and there is no evidence that it ever opened.

Apple requires apps linked with the iOS 27 SDK to adopt the scene life cycle, or
they fail to launch. The player has no `UIApplicationSceneManifest`. LiveContainer
reports the guest's own SDK version to the system libraries (Spoof SDK Version).
RxProbe has the same SDK 27.3 stamp, does adopt scenes, and opens on the same
phone. This fits all the evidence, but no crash report confirms it.

`tools/ios/set_linked_sdk.py` now writes 26.5 into the player's build version
command when it is packaged, both in `package-player.sh` and in RxProbe's
`PlayerUpdate.zip`, and `verify_artifacts.py` expects that version. This keeps
the system behaviour of the player already confirmed on the phone. The user ran
the `59d9ef08` player with only this change (two bytes) and it opens, so the SDK
version was the cause. Do not use
an RxProbe built from an earlier revision for **8. Update RecompileX**: its
player carries SDK 27.3.

The report is now a separate tweak, `tools/ios/stop-report`, that works with the
player already on the phone. Its host test reproduces the stop with stand-in
runtime functions. The iOS library is built in the workspace with clang and lld
18.

**The refused address (December 24, 2026, user log).** The tweak works on the
phone. PRAGMATA maps 0x140000 bytes of direct memory at the fixed address
`0xec00000000`, with flags `0x90` (fixed, no overwrite), protection `0x3f2` and
physical address `0xa32c0000`. Its registers hold `0xec00000000` and
`0xfc00000000`: a 64 GiB range that ends where the console's application area
ends. The iPhone's address space ends at `0x7fc7d68000`, so no iPhone library
change can place that mapping. The other reading, a map over the guest's stack,
is ruled out. Translated code uses guest addresses as host addresses, and
translating each access would slow every game and discard every cached object.

The candidate is to move such addresses while the game is converted, by one
constant distance that keeps their order and differences, when the target host
cannot hold them. That is only safe if the addresses come from few, recognizable
constants. The tweak now lists the page-aligned constants from `0x8000000000` to
`0x10000000000` in the game's code and data, by value and offset, and the free
and used host ranges of 1 GiB or more. It prints no other game content.

**The address limit (December 24, 2026, second user log).** The code scan covered
the whole image and dropped no value. `0xfc00000000` occurs once in PRAGMATA's
code, as a 64-bit `mov` immediate at `0x19260b6`, inside the failing call chain
(return address `0x1926112`). `0xec00000000` does not occur in code, so the game
most likely computes it as the limit minus 64 GiB; the data scan filled its table
with unrelated values and cannot exclude another source. Other high constants are
hashes and masks, so moving every page-aligned constant would be wrong.

The converter now gives iPhone conversions their own application area end; see
[the recompiler notes](RECOMPILER.md#address-limit-on-iphone). Host results:
`rx_address_limit` and all 27 recompiler tests pass, and so do the probe host
tests. A Dreaming Sarah copy with the constant patched in was converted with a
cache filled by the previous converter: 24 of 26 units came from the cache, the
one part with the constant and `Image.s` were built, and the library differs from
the previous one in its UUID and one instruction.

**Run with the moved limit (December 24, 2026, user log).** RxProbe `f224be84`
(IPA `de98ee4d...e1a3`, embedded player `36f5f9f9...5d45`) converted PRAGMATA. The
"fixed mapping" stop did not come back. The log ends after the game opens
`/app0/natives/PS5/runtime.args`, with no message, and the stop report tweak was
switched off, so the cause is unknown: a fault, an exit and the memory limit all
look like this. The conversion log was not included, so the cache reuse is not
confirmed. The tweak now reports all three; its host test covers an abort, a
memory fault through another handler, faults on four threads at once, a trap and
an exit.

**Third stop, first detailed log (December 24, 2026, user log).** The moved pool
works: the game mapped 0x140000 bytes at `0x7400000000` and then about 50 blocks
upwards to `0x7401000000`. The log ends after `protect 0x7400e00000+0x200000`,
less than a second after the game library was loaded, with 8,165 MB still allowed
and no signal or exit report. So it is not the memory limit. Three causes remain: a
fault on a thread whose stack is full, an exit through `_Exit`, which skips the
exit handlers, or a kill from outside. In a converted Dreaming Sarah whose units
were all built without optimization, the largest frame was 513,280 bytes, about 2
bytes for each native instruction. The game's first thread has an 8 MiB host stack,
so a full stack needs deep nesting or much larger functions and is not established.

The tweak now logs each of these cases and gives game threads larger stacks. Its
host tests pass, and its import lookup finds the same slots as `llvm-objdump` in the
released `libkernel.prx` and `libc.prx`.

**Third stop, version 5 log and version 6 (December 24, 2026, user log).** The
version 5 run ends on the same line, about 10 ms after the last position sample,
with a 72 MB first thread stack and no exception, signal or exit report. So a full
stack is unlikely and the cause repeats. The line is logged before `mprotect` runs,
so the stop is in that call or in the code after it. An iOS report from 00:24:12
belongs to the earlier abort at `0xec00000000`; it shows that iOS runs the app with
`CS_HARD` and `CS_KILL`, so a code page that does not match its signature would
close it without a signal. That is the main suspect and is not established. The
user found no iOS report for the third stop, but the abort at 00:34 left none
either, so this does not exclude a kill. Version 6 checks the signature page by
page, reads every code page before the game starts, logs exits from every library
and samples the game without pause. Its signature check is tested against a signed,
a changed and an unsigned library. Its phone-only code ran on Linux against
stand-ins for the Apple functions, and has not run on a phone.

**PRAGMATA: which programs fill the opening frame, and shaders in the GPU's own math (December 27, 2026, from the 21:15
log).** The run used `c3617ce77e2` with *Faster shader math* off. The user saw no difference.

- *Correction.* Inlined additions and multiplications, the change of the run before, were not the main cost. The opening
  screens show 92 to 111 pictures in ten seconds (111 to 137 before), with the GPU busy for 65 to 78 ms of a frame.
- *Confirmed.* On the title screen the GPU works 35 to 100 ms per frame, against about 130 ms before. The picture rate stays at
  2.6 to 3.6 a second, because waiting grew to 100 to 250 ms. The display is held at its highest rate. Metal compiled 1,364 shaders
  again at the start in 128.6 s, and none failed.
- *Finding.* `[gpu-costs]` names the opening frame's 74 ms: the upscaler takes 25 to 31 ms, and three other small programs 13 to
  20 ms together. Their exact translation is about twenty times as long as their own code. It picks the console's NaN bits,
  orders zeros, flushes denormals and imitates unorm and logarithm results for every pixel.
- *Change.* `APS5_HOST_SHADER_MATH` translates float instructions to the GPU's plain operations, half precision included.
  *Faster shader math* in the player, off by default, now sets it instead of `APS5_FAST_F32` and `APS5_HOST_F16_NANS`.
  Operations per thread of the four programs: 22,360 to 3,305, 7,077 to 1,201, 8,793 to 618 and 2,050 to 485.
- *Finding.* In the opening the draw thread waited 10 to 14 ms per frame for the GPU, before a program read an image's memory
  as a buffer.
- *Change.* The image is now stored in the GPU's order there, without the wait, when all pending writes over it are
  known. `APS5_NO_BUFFER_FLUSH_GPU_ORDERED` restores the wait.
- *Change.* An ordered store took a block for untouched when a fill over it was recorded but had not run, and put the older
  image over it. A newer pending write now counts as written. This also concerns the ordered stores that existed before.
- *Checked on Linux.* Pictures of three of the programs in both modes: 86 to 99.6 % of the pixels are bit-identical, and the others
  differ by one step of the 11- or 10-bit format. A new test compares 94,683 results of 64 instructions in both modes. All 62
  driver tests give the results of before in three configurations. Nothing ran on an Apple GPU.
- *Effect.* The first start translates and compiles the saved shaders of every game once more, in both settings of the
  switch. Games, saves, converted libraries and the object cache stay.
- *Next.* The title screen and the level wait for the GPU about five times per frame to read the draw counts of indirect draws.

**Why the GPU is so slow: every exact addition and multiplication was a function call (December 27, 2026, from the 20:16
log).** The run used `035d2699014`. The user saw a little less freezing, about 16 frames a second after the grey screen, 2 to 4
in the menus, and a stop in the new game's scene. Dreaming Sarah and Mortal Kombat run at 60.

- *Finding.* The GPU is the limit from the start: the opening screens keep it busy for 59 to 63 ms of a frame of 73 ms.
- *Finding.* The translated shaders mark additions and multiplications as `NoContraction`, because the console does not
  merge them. SPIRV-Cross, inside MoltenVK, wrote each one as a call of a function marked `[[clang::optnone]]`,
  which Metal may not inline. The upscaler of the opening screens makes about 525 such calls in each of 2.1 million
  threads. In the 15:03 run it was charged with 30 of 90 ms.
- *Evidence from others.* Upstream fixed it in `98cbb7c0` and `95fe5ad4` (October 21 and November 25, 2026). Its author
  measured 26.6 ms before and 6.0 ms after for one pass on an M4 Pro, with the same picture bit for bit. Other projects report
  gains between 1.6 and several times. What it brings here is not measured.
- *Change.* `tools/ios/inline_precise_math.py` lets Metal inline these functions, with contraction switched off inside
  them, and keeps the sign of a zero product (`300681bb`). It also corrects the Metal source that an
  existing cache holds. No translated shader is discarded, but Metal compiles all of them once more at the next start.
- *Change.* While the player builds the shaders of earlier runs for longer than six seconds, a note shows how many are done.
- *Change.* *Hold the display at its maximum rate* in the player's settings, on by default, as in the user's Madeira
  build: a display link asks for the highest refresh rate, so iOS does not lower it while the title is slow.
- *Change.* *Faster shader math*, off by default, sets `APS5_FAST_F32` and the new `APS5_HOST_F16_NANS`. The shaders
  no longer imitate the console's NaN bits. The upscaler shrinks from 110,351 to 65,536 SPIR-V words. They are
  translated again into a folder of their own; the present ones stay.
- *Change.* While `APS5_PROFILE_GPU_EVERY` is set, one frame in 30 seconds runs with every command in a batch of its own, and
  `[gpu-costs]` lists what each one took. The stamps inside a batch no longer measure anything on the phone.
- *Confirmed.* The memory changes of the run before work: 895 MiB of textures stay set aside (they came back within seconds),
  memory without an owner fell from about 650 to 335 MiB, and no new shader took long.
- *Finding.* It still stopped for GPU memory, at 7,859 of 8,192 MiB. Imports of title memory hold 4,448 MiB, textures 989,
  storage images 926 (six growing arrays of one shadow map 324 of them, evicted images that wait for the GPU 352),
  and buffers 577.
- *Checked.* The rewritten stored text equals a new translation in every function the shaders use. Driver and tool tests
  passed, also with every command in a batch of its own. The changed MoltenVK was not built, and nothing ran on a phone.

**PRAGMATA: the first scene of a new game, new shaders, memory and rumble (December 27, 2026, from the 18:48 log).**
The run used `f907faf64c1`. The new game loaded into its first scene for the first time, showed a few pictures and
stopped for GPU memory. The controller rumbled for about two minutes.

- *Confirmed.* Images on the title screen are no longer rebuilt in every frame. It runs at 2.6 to 3.1 frames a second.
- *Finding.* Most of the freeze was Metal compiling very large shaders that the scene uses for the first time, one after
  another: up to 23 s for one, about two minutes in all. Known shaders of this size load in about 3 ms, so this should
  not come back in the next run.
- *Finding.* Then the GPU was short of memory: room was made 448 times. It stopped at 7,813 of 8,192 MiB, with 588 MiB
  left on the phone.
- *Finding.* Title memory that holds only sampled textures is kept out of the GPU's memory, 200 to 420 MiB at a time. It
  came back within seconds: an import next to it opens the pages that both share, and that was taken for a write. Its
  edges went first, and each time the imports were made anew.
- *Finding.* Buffers for fault reports grew from about 125 to 490 MiB. A chunk holds 21 slots, and a program that is
  only cached kept its whole chunk.
- *Finding.* MoltenVK's own memory grew from 210 to 650 MiB when the first tessellated draws came. It takes 512 bytes for
  each vertex, whatever the shader writes, and keeps the buffers.
- *Finding.* Copies of depth surfaces for sampling, 94 to 109 MiB each, stayed for 700 to 2,200 frames without use. One
  shadow map was held as 11 arrays of 5 to 15 layers, 440 MiB in all.
- *Finding.* The title had switched the rumble on before the freeze and could not switch it off. The player renewed the
  last command every 700 ms.
- *Change.* Memory set aside for textures comes back only if something was stored there.
- *Change.* Fault report slots of programs that no work uses are released when at least 16 MiB become free.
- *Change.* `tools/ios/size_tessellation_buffers.py`: buffers of tessellated draws have the size that the shaders write.
- *Change.* Copies of depth surfaces are released once they are idle. A larger array of a surface replaces its smaller
  ones when the cache is full.
- *Change.* The rumble pauses when the title has shown no picture for 3 seconds, and goes on with the next one.
- *Change.* `[gpu-memory] buffers in use by size` lists the largest groups of buffers.
- *Checked.* Driver tests on Linux as before. New tests cover the memory set aside and the replaced arrays, and fail
  without the change; others cover the fault slots, the released copies and the rumble. The MoltenVK change applies to the
  pinned sources, but was not built. Nothing of this ran on a phone, and what it saves there is not measured.

**PRAGMATA: images rebuilt in every frame, and the second stop for GPU memory (December 27, 2026, from the 17:58
log).** The run used `b89cc87c535` with *Faster graphics passes* on. The user saw no gain, and the new game stopped again.

- *Finding.* The title screen ran at 2.7 to 2.9 frames a second, against 3.0 to 3.2 in the 16:34 run, but it did more work
  a frame: 17 instead of 2 indirect dispatches on the main queue. Most likely the title had saved "prioritize frame rate" at the end
  of the run before, so the two are not comparable. In and after the options menu it was 2.1 to 2.3 against 1.5 to 2.0.
- *Confirmed.* One shared buffer keeps the passes in order: no loop had to be ended, and the GPU did not hang. The threads
  without a name, MoltenVK's among them, took 2.6 instead of 7.3 of ten seconds. The stored shader text fell from 354
  to 54 MiB.
- *Finding.* With this setting the scene needs a little more than the 512 MiB that storage images may always hold. While memory is
  short they get no more. So each frame evicted about 80 images that the same frame needed again: 350 MiB of uploads
  and 400 MiB of write-backs a frame, 57 instead of 38 batches, and 1.6 of ten seconds waiting for the GPU.
- *Finding.* The GPU ran out of memory at 7,673 MiB, just below the 7,680 from which the driver makes room. In the last
  sample before it, 483 MiB were finished buffers in the pools, and 629 MiB were left on the phone.
- *Finding.* Copies of layered depth surfaces for storage access were kept until the end of the run. About 250 MiB of images
  outside the cache had no known owner; these copies may be part of them.
- *Finding.* Resolved texture tables were dropped 4,942 times because some depth surface was created or taken again. The title
  does that in every frame, elsewhere in memory. Resolving one table again takes about 10 ms.
- *Change.* While the GPU and the phone have room, images that this or the last frame used may exceed the budget, by at most
  512 MiB.
- *Change.* The driver makes room from 7,424 MiB of GPU memory on, or when the phone has less than 704 MiB left. It first
  releases textures that no recent frame used. While memory is critical the pools of larger buffers keep 64 MiB each.
- *Change.* Layered depth copies are released once they are idle. `[detached-images]` lists images outside the cache.
- *Change.* A texture table stays when no changed depth surface or multisampled target lies under its textures.
- *Checked.* Driver tests on Linux as before, with new ones for each change. Nothing of this ran on a phone.

**PRAGMATA: options fixed, still about 3 frames a second, and a stop for GPU memory (December 27, 2026, from the
16:34 log).** The run used `e48c2601a7e`. The user could change the options and start a new game; sound was better.

- *Confirmed.* All 1,212 stored pipelines were built at the start, none was refused, and "prioritize frame rate" no longer
  closes the game. Converting the shaders again took 512 s once. There was no GPU hang.
- *Finding.* The title screen runs at 3.0 to 3.2 frames a second (2.3 to 2.9 before), and at 1.5 to 2.0 in and after the options
  menu, which sends 71 instead of 38 batches a frame.
- *Finding.* The largest part of a frame is MoltenVK's thread: about 240 of 320 ms, more than half of it in the system.
  In the same loading stage the list of every addressable buffer costs about 4 ms for each submission. A frame has
  about 490 passes, 300 of them for compute, because every Vulkan barrier ends a pass.
- *Finding.* `draw-commit` works 187 ms a frame. About 55 ms of that resolve tables of some 1,650 textures again, although
  the scene repeats them. The driver kept only four tables.
- *Finding.* The new game stopped with `Insufficient Memory`: the GPU held 7,844 of 8,192 MiB. The driver makes room from
  7,936 MiB on, so it never did.
- *Finding.* MoltenVK holds the Metal source of every stored shader as plain text. With the old and the new conversions
  the cache grew from 214 to 354 MiB, and it compiled all of them while loading.
- *Change.* `tools/ios/order_passes.py`: one shared buffer keeps passes in order instead of the list, and compute passes
  stay open across barriers. *Faster graphics passes* in the player's settings brings the list back.
- *Change.* `tools/ios/trim_shader_cache.py` (before `forget_failed_conversions.py`): stored shader text is compressed, and a
  stored shader is compiled when it is first used. `PipelineCache` accepts that the file becomes smaller.
- *Change.* The driver makes room from 7,680 MiB on, keeps twelve texture tables and logs why a table is not reused.
- *Change.* On Apple devices the driver stops timing classes of commands when the stamps measure almost nothing, as they
  did here. Every stamp costs a pass of its own.
- *Checked.* The changed ordering code of MoltenVK ran in a simulation on Linux: 20,000 random command sequences with
  barriers inside and between command buffers. No required order was missing, whether Metal's fences wait for all
  earlier updates or only for the last one; without the shared buffer the second reading fails. Three deliberate
  mistakes were found. Driver and tool tests passed. The changed MoltenVK has not been built, and nothing ran on a phone.

**PRAGMATA stops because GPU passes ran out of order (December 27, 2026, from the 15:03 log).** The run used
`5b07b554681`. It ended after about 300 s in the second loading screen, when iOS stopped a batch that had run for 51 s.

- *Finding.* Memory was not the cause: the GPU held 7,155 of 8,192 MiB, and no room had to be made.
- *Finding.* The sorted list of the large ray tracing tree is damaged. The log still holds the second half of its 201,642
  rows. There about 2,990 rows are in a wrong place, 3,900 are there twice, and 175 have a key but no triangle number.
  This is what remains when a pass reads before all writes of the pass before it are visible.
- *Finding.* The program that never ended (`0x70427bcc00`) does not read the tree. Its groups wait for each other through a
  table that the dispatch before it clears. So the order between two passes was missing there as well.
- *Cause, most likely.* `5b07b554681` stopped MoltenVK from listing every addressable buffer for each pass. That list also
  tells Metal which passes use the same memory. The runs of December 26, 23:11 and December 27, 13:15 had it and show no
  such damage. With the list, trees were damaged on December 26 at 16:20, when dispatches still shared barriers. The
  fences that MoltenVK sets for Vulkan's barriers were not enough alone. Why is not known: in the source each dispatch
  waits for the one before.
- *Change.* MoltenVK lists the buffers again. The higher priority of `draw-commit` and of MoltenVK's thread stays.
- *Finding.* The compute program of 169,743 words was refused again, although its conversion is fixed. MoltenVK treats a
  failed conversion as a good one, keeps the empty result and saves it in the pipeline cache.
- *Change.* `tools/ios/forget_failed_conversions.py` changes that: a failed conversion is not kept, and an empty stored
  one is ignored.
- *Change.* Programs that choose between results of other lanes, or between derivatives, get a new place in MoltenVK's
  cache on Apple devices (`LaneConditions.cpp`). So they are converted again once with the corrected SPIRV-Cross, also in
  other titles. Nothing is deleted. Of 308 different modules of the stored programs the rule takes 145. All 73 that the
  old conversion wrote with a lane operation behind a condition are among them.
- *Checked.* Linux: the driver tests as before, a test for the rule, the tests of the tools. The changed MoltenVK has not
  been built yet, and nothing of this ran on a phone.

**PRAGMATA's frame rate: three causes on the title screen (December 27, 2026, from the 13:15 log).** The 15:03 run did not
reach the title screen, so there is no new number for it. The loading screens ran as fast as before.

- *Finding.* A frame takes about 385 ms. The main graphics queue waits 90 ms of it for the GPU, for the arguments of two
  indirect draws. It waits another 170 ms for the thread that records the draws.
- *Finding.* That thread, `draw-commit`, is the one that everything waits for, but it ran at normal priority while the
  queue workers ran at the highest. In 47 % of the samples it had work, and it got 29 % of a core.
- *Finding.* MoltenVK encodes all passes on one thread. For every pass with a program that uses addresses it listed
  every addressable buffer of the title as read and written, although a residency set already keeps them available.
  About 45 submits a frame then hand such lists to the system. The threads without a name, mostly this one, took 6 to
  7 of ten seconds, more than half of it in the system. It delays the GPU's start and keeps such passes from overlapping.
- *Change.* `draw-commit` gets the same priority as the queue workers, and so does MoltenVK's thread.
- *Change, withdrawn.* The player's MoltenVK no longer listed the buffers when a residency set exists. The entry above
  shows why it does again.
- *Finding.* The same GPU work took about three times as long as on December 26 (storage uploads of 174 MiB: 3.6 ms
  instead of 1.1), and the fast cores ran at about 1.5 GHz. The phone lowers both clocks, so less work per frame counts
  more than spreading it.

**PRAGMATA reaches the title screen again and stops over one compute program (December 27, 2026, from the 13:15 log).**
The run used `5899c1984cc` with "Draw on more cores" on. It passed the second loading screen without a memory error.

- *Finding.* The title screen ran from 280 to 370 s at 2.3 to 2.9 frames a second, no faster than on December 26. The
  GPU works for 118 to 160 ms of a frame now (20 to 50 before) and is idle for 190 to 280 ms.
- *Finding.* The run ended when the title left the options and used a new compute program of 169,743 SPIR-V words.
  MoltenVK refused it seven times. On December 26 the same module was refused with "SPIR-V to MSL conversion error:
  Cannot resolve expression type", so SPIRV-Cross stops, not Metal, and trying again cannot help.
- *Cause.* SPIRV-Cross writes the last blocks of a short loop into the `for (...)` line, ahead of the loop's body. When
  they use a value of the body, it moves that value ahead of the loop, but only if the loop ends in a single block.
  RecompileX folds checks whose result is known, so one block with a memory access becomes a chain of two or more.
  Then SPIRV-Cross either stops with this error or drops the update of the loop's variables. Its newest version
  (`41c2648`) does the same. The failing program's code is in no log, but stored programs of the title, changed so that a
  loop ends in a memory access, give the same error.
- *Change.* `tools/ios/keep_loop_values.py` changes SPIRV-Cross for the player's MoltenVK: such loops are written as
  `for (;;)` with their last blocks in place, blocks that can never run no longer write a loop's end early, and up to 32
  passes are allowed instead of 3, because one valid program needed 4.
- *Evidence.* Of about 4,900 random valid modules, 31 failed before; none of about 25,000 fails now. All 554 modules
  of the stored programs give the same Metal source as before. The Mac has not built this MoltenVK yet.
- *Change.* When a compute program is refused, the log also gets its code.
- *Finding.* The pinned SPIRV-Cross also writes exchanges between lanes, and derivatives, into `?:`, `&&` and `||`. SPIR-V
  runs them for all lanes; Metal then runs them only where the condition holds, and the other lanes read undefined
  values. 142 of the 554 stored modules are written that way. Whether this shows in the picture, for example as
  the noise on the Moon, is not known.
- *Change.* The build script adds seven upstream corrections to SPIRV-Cross. No stored module has a lane exchange inside a
  condition any more. Two related corrections (`bf0e342`, `83fa691`) stay out: with them valid loops fail.
- *Limit.* MoltenVK's cache keeps the Metal source of programs that were converted before. Those keep the old text
  until they are converted again, which needs the user's approval.

**PRAGMATA stops in the second loading screen, for lack of GPU memory (December 27, 2026, from the 12:02 log).** The
run used `78ac1d5bd7c` with "Draw on more cores" off. A run with it on closed as well, but its log was
overwritten by the runs after it.

- *Correction.* The entry for the 10:59 log below first said that the title screen ran at 12 to 13 frames a second and
  that a level appeared. Both were wrong. Those were the opening screens, and the run stopped in the second loading
  screen. The runs of December 26 passed the opening screens at the same speed. The new build has not reached the
  title screen yet, so its frame rate there is not known.
- *Finding.* This run went past the place of the 10:59 stop. At 225 s Metal ended a command buffer with "Insufficient
  Memory". The GPU held 7,732 MiB, below its own limit of 8,192, so the driver never made room. The whole phone had
  run short: about 640 MB were free or held files 10 s before, then new textures took 311 MB and unused buffers 173 MB
  within about four seconds. The three runs that reached the title screen came as low as 596 to 610 MB.
- *Change.* The driver also makes room when less than 512 MiB are free or hold files on the whole device: unused
  buffers first, then textures, then it waits for the GPU. `[working-set]` tells how often and the least that was left.
- *Change.* While memory is critical, title memory that only textures were read from is set aside every two seconds
  instead of every ten, as long as that frees 64 MiB.
- *Change.* The player keeps the logs of the three runs before the last one.

**PRAGMATA stops over a late mark (December 27, 2026, from the 10:59 log).** The run used `704a565aeb4`.

- *Finding.* At the same stage, a recorded draw or dispatch takes 124 to 145 us in the opening screens (169 to 229 us
  on December 26), at the same 12 to 14 frames a second. There the GPU is the limit: 60 ms of a 71 ms frame. One program
  takes 20 ms of it, an upscaler with 2,356 words that writes 3840x2160 pixels. It becomes 110,219 SPIR-V words here.
  Exact NaN bits in its half-precision math are 39 % of that. On the title screen of December 26 the same step took
  under 10 ms of 370, so a smaller one would hardly help there.
- *Finding.* In the second loading screen the driver stopped with "guest writes over native multisample depth". A
  dispatch marks the memory it wrote once when it is recorded, and again when the GPU is done with it. A depth target
  that took over that memory in between saw the second mark as a new write. Before `704a565aeb4` the import waited for
  the GPU, so the second mark always came first.
- *Change.* The second mark of a write that was recorded before the import no longer counts as a new one. That also
  holds for stores through addresses. The test for samples in the GPU's order repeats the late mark; without the
  change it fails.
- *Change.* If title memory under a multisampled depth target does change, the message names the target, the changed
  pages and who wrote them.

**PRAGMATA's frame rate: the processor, not the GPU (December 26, 2026, from the 23:11 log).** The title screen
still ran at 2 to 4 frames a second.

- *Finding.* The GPU works for 20 to 50 ms of a frame of about 370 ms. Fewer or simpler GPU effects, such as no
  ray tracing, would not change the frame rate now. None of the stored programs has a ray tracing instruction;
  the earlier hits lay in data behind the end of three programs. Only part of the title's programs is stored.
- *Finding.* One thread records nearly all draws (13,023 in ten seconds, 665 us each) and is busy for 8.7 of ten
  seconds. 27 % of that is waiting for the GPU: about five draw targets a frame are read again from title memory
  after a wait, and a small multisampled depth target is created and stored back once a frame.
- *Finding.* The processor's clock falls from about 4.5 GHz to 1.5 GHz in the first minute, while two cores' worth
  of threads run. It stays near 3 GHz when all threads together use about one core. So work on any thread costs
  frames, also that of threads that only poll. A third of the processor time was in the system.
- *Change.* Title memory is copied by plain instructions with a fault handler on Apple systems. Each checked copy was a
  Mach message before.
- *Change.* A draw target whose title memory only the GPU wrote is refreshed in the GPU's order, also when it has
  results of its own to store or spans several imports. The CPU waits only if a write in flight is unmarked.
  Fills, copies, key stores and shader writes now mark theirs. `[refresh-waits]` names each target that still waits.
- *Change.* A multisampled depth target with HTILE takes over its memory and stores its samples back in the
  GPU's order. A new test renders six frames this way without a wait, and compares every sample and every byte
  around them. `[depth-memory]` counts both.
- *Change.* Snapshots of shader tables inside the last found memory region are skipped at once, a thread that only
  yields rests for 50 us after 512 yields, and a label wait polls every millisecond after 20 ms.
- *Change.* The log has a `player: processor ms` line every ten seconds with the time of each thread. Threads of the
  title and of the driver have names in it.
- *Finding.* The new game did not stop. The phone was still building very large programs when the user quit: 1,339,897
  words took 86 s, 1,272,956 words 56 s and 736,913 words 31 s. The pipeline cache was saved in between, so
  the finished ones do not have to be built again.
- The Apple parts were checked for syntax, and the copy routine by interpreting its machine code for 0 to 299
  bytes. They have not run on a phone.

**Waits for the GPU that nobody needed (December 26, 2026, from the same two logs).** The frame rate is now
the first priority.

- *Finding.* In ten seconds on the title screen all threads together waited 4.1 seconds for the GPU before they read
  or wrote title memory. In all 225 reads the bytes were the same after the wait. 3.5 of these seconds
  belong to one dispatch that runs twice a frame. The new-game log shows the same.
- *Finding.* That program only updates a 64-bit image with a maximum. Metal has no such operation, so the
  recompiler takes a lock for each texel in a table of the driver, which it reaches through an address. The driver
  saw stores through an address and assumed that the program may write anywhere in title memory. So label
  waits, captures, and reads and writes of the title's own threads all waited for it.
- *Change.* The scan for stores through addresses recognises the address of the lock table: both words from its
  specialization constants, and an index that cannot leave the table. Every other store still counts.
- *Tested.* Of 155 stored title programs translated as on the phone, some of them twice, the answer changes only
  for this one. The scan's new tests, the 64-bit image tests with locks and the 62 driver tests in three
  modes give the expected results. The gain on the phone is not measured.

**Settings, and the first start of a new game (December 26, 2026, 21:45 and 22:05, user logs of player
`74f4fb16132`).** Both runs passed the place of the GPU hang and reached the title screen. None of the new
messages about missing memory appeared, so the logs do not show whether the fix was needed this time. The title
does not declare PRT apertures.

- *Finding, new game.* The run did not crash. The title met a compute program of 1,339,897 SPIR-V words, and the
  phone was building its pipeline when the user quit about 20 seconds later. Programs of 480,000 words
  took 22 to 25 seconds, programs of 250,000 words 8. By that trend this one needs about two minutes. Nothing on the
  screen said so.
- *Finding.* The program just before it in the log falls back to two lanes per invocation, because a barrier sits in control
  flow that one lane decides. That doubles the code. It is most likely the same program; its code is not in the log.
- *Finding, speed.* The title screen runs at about 2.4 frames a second. The GPU works 90 to 120 ms of each frame and
  idles for about 260. The thread that reads the title's commands is the slowest part. In ten seconds
  it waited 2.6 for the GPU mutex, to ask before every indirect draw whether a CPU store into its arguments
  is pending, and 2.3 for the draw thread before dispatches.
- *Finding.* `vkQueueSubmit` took 1.5 ms on average, 2.2 of ten seconds, all under the GPU mutex. MoltenVK encodes the
  whole command buffer inside that call. A comparison of captured snapshots with memory, which only
  reports, took 7 % of the draw thread, and waits for upload buffers another 7 %.
- *Finding, Moon.* The surface that stores which triangle covers a pixel is in order, and so is the depth. The
  target that should hold the normals is noise exactly where the Moon is. So the likely place of the fault is the
  material pixel shaders or what they read, and not shadows or the barycentrics of mesh draws. This is not
  certain: the title uses the memory of these targets again later in the frame, and the report reads them
  at its end. The report left these shaders out, because two others took its space.
- *Change.* MoltenVK now encodes on a thread of its own (`APS5_ASYNC_SUBMITS`). The question about pending stores
  is answered from a list with its own lock. The comparison of snapshots is off on Apple devices
  (`APS5_SNAPSHOT_CHECK`). Submitted work may hold a quarter of the free memory in upload buffers instead of an eighth.
- *Change.* The player turns on the draw pipeline that the project recommends (`APS5_DRAW_PIPELINE` with its three
  companions): a second thread prepares draws, and dispatches queue behind draws instead of waiting for them. The
  library has a switch for it, "Draw on more cores".
- *Change.* While the title waits longer than three seconds for a pipeline, the player shows a note with the
  seconds. With the profile on, the log holds the code of compute programs of more than 300,000 words.
  A picture report writes the code of graphics programs whose memory is too large to include.
- *Tested.* The driver's 62 memory and graphics tests give the same results as before, also with the draw pipeline, and
  also with the phone's memory settings. New tests cover the list of stores, the upload limit, the build clock and
  the report. MoltenVK's thread, the note and the switch have not run on a phone.

**The GPU hang before the title screen (December 26, 2026, 21:02, user log of player `f99848623c0`).** The
memory changes worked: the GPU held 7,355 MiB at most, and 6,856 MiB at the end. After 245 seconds iOS
ended the same batch as in the 19:52 run. It had run for 1.5 seconds.

- *Finding.* The two large programs of that batch do not trace rays. They decide which objects and which parts of them
  are visible. They were first taken for ray tracing programs.
- *Finding.* The second one hands out work through a shared list, and its groups leave when a counter of busy
  groups is zero. The log holds that counter: 216 busy groups, three parts of 72, and none had signed off.
  They had taken 286 of 288 items and asked the list for more only 288 times, so they were not idle either.
- *Finding.* A thread whose read through an address fails keeps running, but the recompiler skips all its later
  stores and atomics. Its group then never signs off, starts the first item again and again, and all
  other groups wait for it. A small test program shows the same.
- *Finding.* The title maps its models in pieces of 64 KiB. At the end 178 of 518 model buffers were only
  partly mapped. The title marks new pieces as ready while the GPU works, and the GPU sees that mark at once, but
  the driver's address table is older than the new pieces. The log has no failed read before that batch,
  which fits a race: the 17:59 run took the same path without one.
- *Not known.* Which address failed. The record of the failure was not printed when the device was lost. Whether the
  title declares its model memory as partially resident (`sceKernelSetPrtAperture`) is not in the log either.
- *Change.* Pages without memory inside a PRT aperture read as zeros through addresses. The address table covers
  them completely up to 8 GiB, and beyond that 64 MiB on each side of mapped memory.
- *Change.* A failed read inside an aperture, or of memory the title mapped after the work was recorded, no longer
  counts as an error. On iOS the same holds for all unmapped memory of the title
  (`APS5_UNMAPPED_READS_ZERO`). The log names the address.
- *Change.* In compute programs whose loops share memory with other groups, a thread goes on working after a
  failed read. It gets zeros. Once a loop of such a program reached its limit, the groups that start
  later leave after 1/64 of the rounds, so one bad dispatch cannot run for seconds.
- *Change.* When the device is lost, the log prints the failure records that nothing had read.

**Two runs that stopped (December 26, 2026, 19:39 and 19:52, user logs of players `87353ff7662` and
`c39fa2fb7aa`).** Neither reached the title screen. They stopped for different reasons, and the older player
is the one that had reached it at 17:59.

- *Finding, newer player.* After 200 seconds Metal refused a command buffer with "Insufficient Memory". The
  last sample shows 8,092 MiB of GPU memory, and the driver was just creating images for a table of 1,633
  textures. Metal recommends at most 8,192 MiB on this phone. No log so far shows more than that. The only
  other run with this error (December 25, 21:02) had grown by 1.8 GB in its last seconds. So the limit is
  most likely the total of the GPU's memory, not free memory of the phone.
- *Finding.* Every depth surface and every copy of a depth plane took its memory twice. MoltenVK
  creates depth textures outside the heap of their memory object, and the heap stays allocated. The memory
  without a known owner follows their size in all samples: 577 MiB of it were 387 MiB of depth images and
  190 MiB of other things.
- *Finding.* Sampled textures that no frame used any more were kept, because only storage images and buffers
  were released when idle.
- *Finding, older player.* After 206 seconds iOS ended a batch that had run for 2.8 seconds
  (`kIOGPUCommandBufferCallbackErrorHang`). It held two large programs (106,085 and 170,675 SPIR-V
  words) whose groups share a work list. The entry above explains them. Their loops could take a million rounds each, and nested loops
  multiplied that.
- *Not known.* Why those loops did not end. The memory of the tree is not in the log. A damaged tree, as in
  the 16:20 run, would explain it.
- *Change.* On MoltenVK depth images get a dedicated allocation, which has no heap.
  `APS5_DEDICATED_DEPTH_IMAGES=1` does the same on other drivers.
- *Change.* The driver keeps 256 MiB below Metal's limit. It first releases unused textures and buffers, and
  then waits for the GPU and releases what that work held. `[working-set]` lines show it.
  `APS5_GPU_WORKING_SET_MIB` sets another limit, 0 turns this off.
- *Change.* While memory is short, sampled textures that were unused for some frames are released too.
- *Change.* All loops of a program that share memory with other groups now count together. The limit falls
  with the size of the program: about a million rounds up to 16,384 words, 98,304 at 170,675 words.
  These programs have to be compiled by Metal once more.

**The title screen loads (December 26, 2026, 17:59, user log and screenshot of player `c39fa2fb7aa`).** For
the first time the Moon, the Earth, the logo and "PRESS ANY BUTTON" are on screen. The run took about 600
seconds and the user ended it. No loop was ended and the log has no GPU error.

- *Finding.* The early screens run at 6 to 9 frames per second. The title scene started with about one
  frame in four seconds and reached 1 to 1.5 per second at the end, while its shaders were still being
  compiled. The GPU worked 210 to 330 ms per frame and waited 420 to 700 ms for the processor.
- *Finding.* 9.1 to 9.8 of the phone's 12 GB were wired and 100 to 280 MB free. The same work takes 10 to
  100 times as long as at 6 GB: a captured draw 1 to 20 ms instead of 0.1. So wired memory is still the first
  thing to reduce. 4.67 GB of it are title memory in the imports, about 0.65 GB of that only textures of
  which the driver holds its own images.
- *Finding.* About 200 MB per ten seconds went into copies in GPU memory and back again. They help a card
  with its own memory. The phone has one memory for both.
- *Finding.* The Metal pipeline cache (131 to 151 MB) was saved 12 times, for up to ten seconds each.
- *Not known.* The surface of the Moon is wrong. Its outline is smooth and its texture is visible, but
  bright and dark flat pieces cut through each other. The log does not hold what is needed to tell wrong
  normals, wrong shadows and wrong heights apart.
- *Change.* On macOS and iOS buffers are no longer copied to separate GPU memory.
  `APS5_DEVICE_LOCAL_COPIES=1` brings the copies back.
- *Change.* A pipeline cache above 32 MiB is saved once it grew by a thirty-second or after five minutes.
- *Change.* While iOS is short of memory, title memory that holds only sampled textures leaves the imports.
  A write by the title or a described buffer over it brings it back. A shader that reads it through an
  address ends early once and brings it back for good. `APS5_NO_TEXTURE_MEMORY_ASIDE=1` turns this off.
- *Change.* The menu of the player (tap with three fingers) has **Report picture problem**. It writes one
  frame to `player.log`: its draws and dispatches, the programs and small copies of the images and depth
  surfaces. `tools/picture_report.py` turns them into pictures.
- *Checked.* The driver tests pass on Linux as before, also with memory set aside at random between
  dispatches. The report was read back from a software Vulkan device. None of this ran on a phone yet, and
  how much memory the textures give back there is not known.

**A large tree over damaged keys (December 26, 2026, 16:20, user log of player `907a5dd7`).** The
run took about 380 seconds. The limit stayed at 8 GB and iOS sent two memory warnings. The second loading
screen ran to its end again. Then a compute program ran for 34 seconds and iOS stopped the GPU.

- *Finding.* The ray tracing job built a tree over 201,642 triangles. Its sorted key list was damaged, so
  5,946 inner nodes had no parent. Twelve loops over that tree were ended by the loop limit. The program
  that then used the tree has loops that share memory with other groups. These had no limit.
- *Finding.* A tree over 125,000 triangles in the same run was right. The title mapped the memory of the
  large one about 13 seconds before its first use.
- *Checked and not the cause.* On the Mac (M4, macOS 27.0.1, `tools/ios/zero-pages/check.mm`) GPU writes to
  file memory survive syncs, holes in the file and idle time, and one fence covers all passes that update
  it. The driver uses one queue. The first sort program reads only described buffers, and these never see
  unused memory as zeros. In the simulator it sorts all 201,642 rows in 99 groups without a mistake. No empty memory was given back in the last 75 seconds before the failure.
- *Not known.* What damaged the keys. The numbers fit about 940 rows of the last sort group that got lost
  in the first pass, and also about 460 rows that the digit counts missed. They can't tell these apart.
- *Change.* Loops that share memory with other groups now end after 128 times as many rounds as the loops
  that follow links, about a million. A damaged tree can still cost a part of the picture.
- *Change.* On macOS and iOS each dispatch of a compute ring has its own barriers again. The tree jobs
  shared them for the first time in this player, because their buffers were no longer copied. They saved
  a few dozen barriers per second. `APS5_DISPATCH_OVERLAP=1` brings them back.
- *Change.* The report after an ended loop covers 120 dispatches instead of 40, takes the memory of
  the sorts and then the memory nearest to the failing program first, and accepts regions up to 4 MiB.
- *Change.* Zero memory next to or under an import is no longer swapped for fresh pages, and dispatches
  that were recorded before are checked again after memory was given back. Neither explains this run.

**The level is reached, the phone is out of memory (December 26, 2026, 14:54, user log of player
`c04a46ec`).** The run took 423 seconds instead of 188. The second loading screen ended and the title
drew the first frames of the level, a black picture, at one frame in ten seconds. Then iOS ended it.

- *Finding.* The lane order now covers the variant of the sort (`0x70427c2300`). The small tree no longer
  loops: the log has no loop that was left and no GPU error.
- *Finding.* The app itself had 0.9 GB left. The phone had about 100 MB free, because 9.8 of its 12 GB
  were wired: 4.6 GB of title memory and 3 GB of images and buffers for the GPU. iOS had compressed
  1.4 GB of the 1.7 GB heap. 62 to 70 percent of the processor time was spent in the system, and a draw
  or dispatch took about 25 ms instead of one. The low frame rate is this shortage, not the GPU.
- *Finding.* At 387 seconds the memory limit of the app fell from 8 GB to 6 GB. All earlier runs kept
  8 GB until the end. The reason is not in the log.
- *Change.* Buffers whose start is not a multiple of 16 bytes were copied by the CPU when they are larger
  than 1 MiB and the program is a dispatch or loads through addresses. At the start of the level that
  were about 1,100 copies with 13 GB, and 560 MB of them stayed allocated. Such buffers are now bound in
  place, and the shader adds the rest of the offset, as it already did for simple draws.
- *Change.* Copies that nothing uses for four trim rounds are dropped when memory is low.
- *Change.* 917 MB of the wired title memory held only zeros in blocks of 1 MiB. Under memory pressure
  runs of at least 4 MiB of zeros leave the imports again, after the GPU is idle and with the writes to
  them watched. The random tests of the unused memory do this between their steps (3,000 seeds).
- *Change.* The player logs when iOS changes its state, memory pressure, heat and Low Power Mode.
- *Not known.* What the picture shows once frames come faster, and how much of the shortage is left. The
  two doubled rows of the entry below can't be checked, because nothing failed and no dump was written.

**The sort ran without lane order (December 26, 2026, 10:56, user log of player `dfd67db4`).** The
run took about 188 seconds. The process used 4.4 to 5.3 GB. The chains ran in order, the small tree over
1,008 instances hung the GPU again, and the log held the memory of that job for the first time.

- *Finding.* The boxes, the sort keys, the digit counts, the prefix sums and the tickets of all eight
  passes are right. The sorted rows are not: among equal digits each wave placed its rows in the order in
  which the GPU ran the shared memory counters, not in lane order. The tree over them is damaged.
- *Cause.* A compute program can have a second pipeline: a variant that catches stores to title memory
  that was never used, or one for a later part of a large dispatch. Only the first pipeline got the lane
  order and the loop limit. The variant was built from the unchanged module. In the
  last three logs the sort and three other programs of the job ran as such variants.
- *Change.* One function builds the module for both pipelines. A test follows a chain of links longer
  than the limit through both. On the old code the second part follows all 2,938 links.
- *Checked offline.* The sort in the phone's form (32 lanes per subgroup, two lanes per invocation) ran in
  a simulator that runs the counters in random order. Without the lane order about 200 of 756 rows are
  wrong after the first pass, with it none after eight.
- *Change.* The loop limit is 8,192 rounds instead of 65,536. The job runs its rotations eleven times in
  one command buffer, and with the old limit that still took longer than iOS allows. The memory dump now
  takes regions up to 1 MiB, because the boxes of the tree were left out.
- *Not known.* Two of 756 rows were in the result twice and two were missing. One of the missing rows was
  overwritten in the last pass because of a double from an earlier pass. The wrong order alone does not
  make doubles in the simulator. The idea of the entry below, that the two groups of the sort ran out of
  order, is wrong: they ran in order here.

**A chain ran all at once (December 26, 2026, 10:38, user log of player `b158be1f`).** The run took
about 197 seconds and stopped earlier in the job than the run before. The process used 4.4 to 4.7 GB.

- *Finding.* The GPU stopped in the program that compacts a tree. Its groups wait for each other. Player
  `4169a774` ran it in 264 parts, this one ran it whole: 345 ms for 264 groups, then 503 ms for 8. The
  search for waiting loops in `b158be1f` asked whether the end of a loop depends on the coherent load.
  Where one wave spans two subgroups, the halves decide that together through workgroup memory, and the
  search did not follow the value there. This is a fault of that change, not of the title.
- *Change.* Every loop with a coherent load that stores nothing outside of the group counts as a wait
  again. A test translates such a wait with two subgroups per wave. Over the 60 programs from the logs, in
  both forms, no program that was a chain in `4169a774` is lost, and the second sort stays recognised.
- *Not known.* The second, small tree was not reached, so the loop limit was not needed and says nothing
  yet. In this run the first small tree was sorted by one group. The 1,008 instances that looped before
  need two, and these two did not run in order at that time. That may be why the tree was damaged.

**The large tree is built, a small one loops (December 26, 2026, 04:12, user log of player
`4169a774`).** The run took about 185 seconds. The process used 4.0 to 5.2 GB.

- *Finding.* The 490 groups that stopped the last run now finish. The next stop is a batch of 18
  dispatches that builds a second, smaller tree over 1,008 instances. The same job finished once about
  15 seconds before, when each program still ran alone in its first command buffer.
- *Checked offline.* Every step of the job was run with the programs from the log over known instances:
  counting, prefix sum, eight sort passes, tree, boxes and twelve rotations. The translated modules are
  right in the form the phone runs, with 32 lanes per subgroup, two lanes per invocation or two
  subgroups per wave, and with the groups in any order. The fault is therefore not in the translation.
- *What makes it loop.* Of 23 injected faults only those that leave parts of an older tree in place make
  the tree endless: a tree step or a box step that runs too few threads, or one that reads the parents or
  children of the build before. A single missing thread is enough. Lost or repeated rotations, wrong
  counters and wrong bounds do no harm.
- *Change.* A compute program leaves a loop that loads its next place from memory after 65,536 rounds
  (`APS5_LOOP_LIMIT`). The picture can miss parts then, but the device stays. The log names the program
  and holds the inputs and the memory of the dispatches before it, which shows what step left old data.
  All programs of such a batch get command buffers of their own from then on.
- *Change.* The second sort is recognised as a chain. Its loads go through an address in a function of
  its own, which the search did not follow, and the driver's own bookkeeping looked like a work list.
- *Not known.* Why old data is left on the phone. The software device does not show it.

**The sort runs, the tree after it does not end (December 26, 2026, 03:32, user log of player
`cfd83a0a`).** The run took about 188 seconds and got past the sort. The process used 4.0 to 5.2 GB.

- *Finding.* The next stop is a dispatch of 490 groups in the same job, the build of the ray tracing
  tree. It took 7.2 seconds and hung the GPU. The program improves the tree level by level. For each
  node it walks up to the root to find its level, and it only ends quickly in a sound tree.
- *Suspected cause.* The sort before it needs lane order: all lanes of a wave add to a shared memory
  counter in one instruction, and each lane uses the value it gets back as its place among equal keys.
  The console handles the lanes in ascending order. Vulkan and Metal do not promise any order. With the
  lanes reversed on a software device the same shader leaves 996 of 33,692 entries in the wrong place.
  A tree over unsorted entries can contain loops. Which order the phone uses is not known.
- *Change.* On Apple devices the driver rewrites shared memory additions whose result is read. For each
  counter one lane adds the sum of the wave, and every lane gets its place from the lanes below it
  (`APS5_ORDERED_SHARED_ATOMICS`). It works on the translated module, so the stored shaders stay valid.
  Metal compiles the changed pipelines again.
- *Report.* A lost device now also prints the last 96 dispatches in order and the guest code of up to 48
  programs that ran last, to run the build of the tree on a computer if it is still wrong.
- *Evidence.* `agc_driver_shared_atomic_order_tests` compares every lane with the console's order, also
  beside inactive lanes. The sort shader from the log still sorts correctly with the change. The driver
  tests give the same results as before, also with the change turned on. It has not run on a phone.

**The hang is a sort whose groups wait for each other (December 26, 2026, 02:48, user log of player
`5b69cf5d`).** The run took about 145 seconds and ended at the end of the second loading screen, as
before. The process used 4.5 GB.

- *Finding.* The new report names the work: a dispatch of 33 groups. Its first run took 489 ms, its
  second hung the GPU after 505 ms. The program is one pass of a radix sort. Each group takes a number
  and waits in a loop until the group before it has stored its counts.
- *Cause.* The loop reads the counts with a coherent load, which the recompiler translates as a
  `Volatile` load. On the phone's GPU such a load may keep returning an old value, and the GPU does not
  promise that the group before gets time to run while others wait. The shader debt list already names
  the first part for another GPU. Which of the two it was is not known.
- *Change.* The driver looks for a coherent load in a loop of the translated shader. Such a dispatch
  over one row runs one group after the other with a memory barrier between them, so no group has to
  wait. An indirect one reads its size on the CPU first, to be divided the same way. Atomics in the
  memory of their own group no longer count as a shared work list.
- *Evidence.* The sort shader from the log, run on a software device outside the repository, sorts
  correctly whole and with 1, 2, 33 and 120 groups one after the other. `agc_driver_dispatch_parts_tests`
  covers a chain of 200 groups, direct and indirect. It has not run on a phone. The shader recompiler is
  unchanged, so the stored shaders and the compiled game stay valid.

**The slow program is solved, a hang remains (December 26, 2026, 01:40, user log of player
`20b610d3`).** The run took about 135 seconds and reached the level load faster than before. It ended
with a GPU hang. The process used 4.6 GB, and the phone had about 1 GB left.

- *Parts work.* The culling program with 576 groups went from 1,000 ms to 2 ms per frame. Two programs
  with the same work list went from 300 ms to 2 ms and from 73 ms to 1 ms. That confirms the hypothesis
  about spinning waves.
- *Finding.* The hang came about 15 seconds later, as new shaders of the level came into use. The log
  does not name the batch: Metal signals a failed command buffer as finished, so the driver had already
  dropped its record when it noticed the loss.
- *Change.* The driver keeps the last four finished groups of batches. After a loss it prints them with
  their time, dispatches, draws and indirect arguments. With `APS5_PROFILE_DRAW` it also prints the
  guest code of up to four programs from the longest one.
- *Change.* A compute program runs its first time in a batch of its own. If it hangs there, the log
  names it alone. A dispatch of 64 groups or more in one row, whose shader has an atomic in a loop,
  starts in 8 parts and is never run whole. So other programs with such a work list do not take a second
  the first time.
- *Next step for speed.* Before the level load the GPU takes about 51 ms per frame. One dispatch takes 16
  ms of it and two others 5 and 4 ms. `APS5_PROFILE_DRAW` now also prints the code of up to six programs
  that take 2 ms or more per frame.
- *Evidence.* `agc_gpu_pace_tests` and `agc_driver_dispatch_parts_tests` cover the rules, also with
  shaders that the recompiler translated. The driver tests give the same results as before, also with the
  limit at 1 ms. It has not run on a phone. The stored shaders and the compiled game stay valid.

**One slow program, named (December 25, 2026, 22:33, user log of player `bbb1f9b2`).** The run took
about 250 seconds and ended with a GPU hang again. The process used 4.2 to 4.5 GB, and the phone had
about 1 GB left.

- *Finding.* `[slow-gpu]` names one program that takes 1.21 to 1.27 seconds alone in a batch, in every
  frame of that stage: a dispatch of 576 groups. Its code culls objects with a work list. All 576 waves
  take work from shared counters, and waves without work spin on them until no wave is busy.
- *Hypothesis.* On the phone's GPU the spinning waves take the time of the working ones. That would
  explain the time and hangs that come at random. The log does not prove it, and it does not name the
  batch that hung, because this path did not print it.
- *Change.* A slow direct dispatch is timed in 1, 8, 32, 16 and 4 parts, one frame each. The parts run
  one after the other with a memory barrier between them. The fastest way stays if it saves at least a
  fifth. `APS5_NO_SLOW_DISPATCH_PARTS` turns it off. The waves of this program count themselves as busy
  only after they took work, so no part waits for a later one.
- *Also.* A slow program now starts a batch of its own, so its time is its own. The log names programs
  from about 62 ms and the guest code of up to five. Every wait that finds the device lost prints the
  running batch.
- *Evidence.* `agc_gpu_pace_tests` covers the rules. `agc_driver_dispatch_parts_tests` runs one dispatch
  with every part count on a software device and counts each thread once. It has not run on a phone. The
  shader recompiler is unchanged, so the stored shaders and the compiled game stay valid.

**A GPU hang instead of a memory limit (December 25, 2026, 22:00, user log of player `a42d3924`).**
The run took about 197 seconds and reached the same stage as the run before, sooner.

- *Finding.* Metal stopped a command buffer with "Caused GPU Hang Error"
  (`kIOGPUCommandBufferCallbackErrorHang`) and the device was lost. Memory was not the cause: the
  process used 4,276 MB, and the phone had 175 MB free and 957 MB of file pages.
- *The upload limit works.* The table of about 1,570 textures was built twice without a jump. Batches
  were limited to 32 to 63 MiB of upload buffers.
- *Slow programs.* The last sampled frame took 3,941 ms on the GPU, 3,634 ms of it in three compute
  programs: 6 dispatches of 231 ms, one of 1,125 ms and 6 of 187 ms. The run before had one frame like
  it (4,127 ms) and went on. Which command buffer hung is not in the log. Shortly before, labels that
  a recorded batch had to write were more than a second late, so slow work probably shared a batch.
- *Change.* The driver now times each batch. A compute program from a batch of 250 ms or more ends
  every batch it runs in, until it proves fast (`APS5_SLOW_BATCH_MS`, on macOS and iOS). A lost device
  prints which batch was running and with which programs. With `APS5_PROFILE_DRAW`, `[slow-gpu]` lines
  give the time of slow programs and the guest code of up to three.
- *Evidence.* `agc_gpu_pace_tests` covers the rules. The driver tests give the same results as before,
  also with the limit at 1 ms. It has not run on a phone. If a single dispatch hangs, this
  change does not prevent it, but the log names it. The stored shaders and the compiled game stay valid.

**The phone's memory ran out, not the app's (December 25, 2026, 21:02, user log of player
`a1710b3c`).** The longest run so far: 310 seconds. The GPU ended it, not iOS.

- *Finding.* Metal refused a command buffer with "Insufficient Memory"
  (`kIOGPUCommandBufferCallbackErrorOutOfMemory`), the device was lost and the player stopped with
  `vkQueueSubmit` result -4. The process used 5,605 MB with 2,586 MB left under its own limit. The
  phone had 60 MB free, 504 MB of file pages and 9,588 MB wired.
- *The file works.* It took 2,898 MiB of direct memory in 443 ms. The process stayed between 3.3 and
  4.6 GB until the last seconds, against 7 to 7.8 GB in the run before.
- *The jump.* In the last 5 seconds the process grew by 1,887 MB, 1,836 MB of that in graphics. One
  indirect dispatch reads a table of 1,632 textures. The driver read 979 MiB of guest memory in that
  window, nearly all for these textures, against 313 MiB when the table was built before, so the game
  had probably loaded larger versions. Each texture takes its image and an upload buffer of about the
  same size, and up to 1 GiB of upload buffers may wait for the GPU. That accounts for the jump.
- *Why all of them were new.* The cache dropped 1,640 textures between the two builds. A large pixel
  shader was built in that time, and the driver drops the cache to make room for the Metal compiler
  when memory is short.
- *Change.* The limit on waiting upload buffers now follows the memory that is left: a sixteenth of it
  per batch, between 32 and 512 MiB, and twice that in flight. With 1 GiB left, 1,400 uploads of
  700 KiB hold at most 193 MiB at once instead of 957. Devices without a memory limit are unchanged.
  `[kept-bytes]` lines under `APS5_PROFILE_DRAW` show when the limit was reached.
- *Evidence.* `agc_recorder_kept_bytes_tests` covers the limit. The driver tests for memory, textures
  and recording give the same results as before, also with the limit forced down to 4 KiB, where
  nearly every upload submits. It has not run on a phone. The stored shaders and the compiled game
  stay valid.
- *Still open.* The images of that table need about 1 GB, and the title's own copy of the same data
  stays wired in the imports. If the level needs much more memory, that copy has to leave the imports.

**Direct memory in a file (December 25, 2026, 17:06, user log of player `f78b2073`).** The longest
run so far: 176 seconds. The log ends without an error, a signal or an exit.

- *Finding.* Most of the time the process used 0.5 to 1 GB less than before. In the last second it rose
  from 7,350 to 7,750 MB, 249 MB of that in graphics, with 440 MB left. That points to the limit of
  about 8,192 MB once more and is not proven. The whole phone had 169 MB free and 984 MB of file pages.
- *Zeros.* 986 MiB stayed out of the imports and 236 MiB of zeroed memory went back, which lowered the
  footprint by 235 MiB. The pass over the imports took 328 us per build instead of 533 to 1,072.
- *Measured on the user's Mac.* `tools/ios/zero-pages/check.mm` shows that macOS does not count the
  pages of a shared file mapping: 64 MB in such pages raised the footprint by 5 MB. The GPU can write
  them through one Metal buffer, and filling them takes as long as before. Not measured on iOS.
- *Change.* On iOS a temporary file now backs direct memory once a title has mapped 768 MiB. Each piece
  of 1 MiB moves there before the GPU first imports it, while its pages are protected against writes.
  About 3.3 GB of PRAGMATA's memory should leave the count this way.
- *The phone's own limit.* The pages stay in memory while the GPU uses them. `ProcessMemoryLeft` now also
  looks at the free and file pages of the phone, so idle images and buffers still go in time. Spare
  copies of texture data are dropped when memory is short.
- *Evidence.* The iOS version of direct memory and of the write watch ran on Linux against stand-ins for
  the Apple functions, with a real file. The memory tests pass except the checks of the Linux file,
  which do not apply, and so do 360 random sequences and moves while three threads write. It has not
  run on a phone. The stored shaders and the compiled game stay valid.

**Zeros count as empty memory (December 25, 2026, 14:41, user log of player `d3e66707`).**
The run ended at the same point as the last one, after 150 seconds with 180 MB left and a peak of
8,217 MB, without an error in the log.

- *Finding.* After ten seconds 786 MB stayed out of the imports, after twenty only 62 MB. The title
  fills most of its memory with zeros while it loads, and every write took a cell into use. At the end
  1.6 GB of 4.0 GB still held only zeros, 511 MB of it in one piece.
- *Change.* A write into an empty cell now counts only if it left something other than zeros. The
  driver looks at the written blocks alone. On iOS it also gives the zeroed pages back: direct memory
  consists of pieces of 1 MiB, and a piece that holds only zeros is replaced with fresh memory while
  its pages are protected against writes.
- *How pages are given back.* `tools/ios/zero-pages/check.mm` tried the ways on the user's Mac
  (macOS 27.0.1, M4). `MADV_FREE_REUSABLE` and `MADV_FREE` do not lower the footprint of memory
  entries. Fresh memory does, at 6 us a piece, and a Metal buffer over many pieces works.
- *Bookkeeping.* The pass over the imports took 101 us per build before this feature and 533 to
  1,072 us with it, because every new mapping made the driver list all 12,000 mappings. It now looks at
  the changed ones: 40 us for a new mapping, measured on Linux with 12,000 mappings.
- *Speed.* Every program took 1.1 to 1.7 times as long on the GPU as in the run before, copies and
  fills too, so the phone was probably hot. That is not established.
- *Evidence.* The tests now also write zeros, and let a thread write beside the dispatches. The iOS
  write watch ran on Linux against stand-ins for the Apple functions and passes the same tests and 400
  random sequences. The renewal of direct memory itself is only checked for syntax here. The stored
  shaders stay valid.

**Empty memory leaves the imports (December 25, 2026, 13:15, user log of player `d64530c9`).**
The run lasted 150 seconds, the longest so far, and ended with 180 MB left after a peak of 8,213 MB.
The log stops without an error.

- *Finding.* Tweak 23 counted pages that hold only zeros: 1.5 to 2.0 GB of the 2.4 to 4.3 GB the
  title maps, 1.3 GB of it in blocks of 4 MiB and 512 MB in one block of 768 MiB. All of it is
  resident, because importing a range into Metal makes every page of it resident.
- *Change.* The driver now looks for memory that nothing ever touched before it imports a range, and
  leaves cells of 2 MiB out. Address-based shaders see one shared buffer of zeros there. Their stores
  still arrive: they go to the store pages and are written to memory when the batch ends. A write by
  the CPU, a buffer, an image or a label takes the cell into use. A border of 64 KiB between used and
  unused memory stays imported, so that an access across it works.
- *Also.* The copy of a depth plane sizes its staging buffer for the slices it really copies and gives
  back large ones, which held 128 of its 257 MiB.
- *Evidence.* `agc_driver_unused_memory_tests` compares random sequences of loads, stores, chained
  dispatches, buffers and remaps with plain memory: 2,800 sequences pass, 600 of them without the
  cache of address spaces. The other graphics tests give the same results
  with the switch on and off, except `agc_driver_bda_store_heap_mirror_tests`, which counts the bytes
  of a store path that untouched memory no longer takes.
- *Limits.* How much of the empty memory was really never touched is not known: the title may have
  zeroed some itself. The `[unused-memory]` line of the next log shows it, and names who took large
  pieces into use. The part that catches CPU writes on iOS is only checked for syntax here.
  The stored shaders stay valid.

**Faster and further, still ended by the memory limit (December 25, 2026, 10:46, user log of player `d6b5cd01`).**
The run ended after about 124 seconds with 53 to 122 MB left and no error in the log. It got further
than any run before, because the title loads faster: 120 to 129 pictures in ten seconds instead of
72 to 87, and 53 to 57 ms of GPU work per picture instead of 75.

- *Memory.* The changes of the last build worked: the sampled heap is 1,149 instead of 1,470 MB and
  most freed buffers go at once. The title's own memory grew from 4.0 to 4.2 GiB meanwhile.
- *Idle buffers.* The driver held 279 MiB of unused device buffers, but its pool reports only 64 to
  98. Each depth and each multisampled surface made a pool of its own, with a limit of 128 MiB each,
  that nothing trimmed. They now share the device's pool. Copies of depth planes that were not
  sampled for a while are released when memory is short.
- *Copies for nothing.* Before dispatches that replace a whole image, the driver stored about 38 GB
  of old content in this run. The switch that skips this ignored images with DCC and memory with a
  depth surface in it, which covers all of PRAGMATA's cases. It now handles both, and the player
  turns it on. Without the store the new image also needs no upload.
- *Waiting.* The thread that records draws waited 2.8 to 4.8 of ten seconds for the GPU before
  such stores. For images without DCC the GPU already keeps the order by itself; images with
  DCC now do the same when nothing pending touches their keys.
- *Evidence.* `agc_driver_replaced_images_tests` runs 24 random sequences of stores and loads on four
  surfaces that share memory, with and without the switch, and compares memory and every load. The
  stored shaders stay valid. Not built for iOS yet, and the gain on the phone is not measured.
- *Open question.* All of the title's memory is resident, also one block of 768 MiB from which only
  part may be in use: Metal keeps every page of an imported range resident. Tweak version 23 counts
  the pages that hold nothing, in blocks of 16 KiB to 16 MiB.

**Memory ends the run in the second loading screen (December 25, 2026, 09:39, user log of player `842b0589`).**
The vertex formats work: the run passed the point where the last two ended and lasted about 162
seconds, 40 more than before. The log then stops without an error. The last sample shows 8,079 MB
in use, a peak of 8,205 and 112 MB left, so iOS most likely ended the app at its limit.

- *What grew.* In the last 20 seconds the title's own memory grew from 3.9 to 4.2 GB and the
  driver's graphics memory from 1.75 to 2.16 GB.
- *What holds the heap.* 1,470 MB were sampled. Draw cache 230 MB, resource plans with their image
  modes about 300 MB, copies of shader code about 165 MB, dispatch cache 61 MB, thread stacks
  52 MB, a table with one entry per page of direct memory 46 MB.
- *Fix.* On iOS the draw cache keeps 64 instead of 256 MiB, and its entries no longer reserve more
  than they hold. The player limits the resource plans to 96 MiB and the result memo to 64 MiB,
  with switches that are not part of the shader cache key. Thread stacks use memory only where
  they are touched. The page table is gone: the block list has the same information.
- *Buffers.* On MoltenVK every freed buffer waited for an idle queue, over 100 MB at a time. Only
  buffers with a device address need that; the others are now freed at once. The `[destroy]` line
  counts both.
- *Little memory left.* Below 1.5 GiB images unused for 30 presents are released, below 768 MiB
  those unused for 8 and all unused buffers. Before, it was 120 presents and 2 seconds.
- *Expected.* About 450 to 550 MB less at the point where this run ended. Whether that is enough
  depends on how much more the title loads, which no run has shown yet.
- *Evidence.* Unit tests for the destruction rules, the trim and the cache limits. 60 threads with
  a stack each now take 3.8 MB on Linux instead of 60. The recompiler sources are unchanged, so
  stored shaders stay valid. Not built for iOS yet.
- *Speed.* Turning unit shadows off gave no clear gain: about 7.5 frames per second. Per frame the
  driver still copies about 130 MiB out of images and 120 MiB back, because several images share
  memory. `[storage-pairs]` now also names the draw or dispatch that needs each copy and whether
  it replaces the whole image. In the last ten seconds the thread that records draws waited 39
  percent of its time to store images; tweak version 22 keeps eight levels of each wait's stack.

**The second loading screen needs a packed integer vertex format (December 25, 2026, 02:16, two user logs of player `246d0798`).**
The trimmed mesh works: `[mesh-interface]` lists the components as expected (`1:xyw, 4:xyzw,
7:xyzw, 10:xyzw, 13:x`), all stored pipelines were built, and the wait before the title fell from
24.9 to 3.7 and then 0.3 seconds. Both runs finished the first loading screen and ended in the
second after about 120 seconds: `device does not support vertex format 68`.

- *Cause.* The title stores four integers of 10, 10, 10 and 2 bits in one vertex attribute. Metal
  can only fetch the normalized forms of that layout.
- *Fix.* The driver keeps the format in the pipeline's description and key. When it creates the
  pipeline, it fetches the attribute as one 32-bit integer and unpacks it in the vertex shader
  (`Graphics/src/VertexFormatUnpack.cpp`). This covers the unsigned, signed and both scaled
  forms. Stored shaders and stored pipelines stay valid.
- *Evidence.* `agc_driver_packed_vertex_unpack_tests` draws 4,096 vertices in each of the four
  forms on llvmpipe and reads back every component exactly.
- *Memory.* Both runs reached 7.5 GB and had about 0.75 GB left. The title's own memory takes
  3.9 GB and the heap 1.45 GB, of which 0.6 GB are compressed.
- *Unit shadows.* These device-local copies of image memory took 353 to 430 MB. In ten seconds
  the driver wrote 9.2 GB of image data into them and copied 6.6 GB of that back to the title's
  memory. On a phone both are the same memory, so they are now off on iOS. Setting
  `APS5_UNIT_SHADOW_MIB` turns them on again. Nine tests of images that share memory pass both
  ways. In the recorder tests one check fails without shadows on llvmpipe only, whose stores
  count as CPU writes; the rest pass. The effect on the phone is not measured yet.
- *Heap.* Tweak version 21 samples every heap block with a chance in proportion to its size and
  writes `heap place` lines that name the code holding the most.

**Metal takes meshes of up to 32,768 bytes (December 25, 2026, 01:37 and 01:44, two user logs of player `bf18f43a`).**
Both runs ended at the same draw. Memory was not the cause: 6.0 to 6.5 GB were in use and
about 2 GB were left. Metal refused the mesh pipeline of the new scene with `Total mesh size
(35328) exceeds the maximum mesh size allowed (32768)`. The driver tried three times, 12 seconds
apart, then the title stopped. In the second run the stored pipeline was refused before the
title too, which added 24.9 seconds to the start.

- *Cause.* The program is a real mesh shader with up to 128 vertices and 128 primitives per
  group, so its groups cannot be made smaller. For barycentrics the driver copies the position
  and four parameters of each corner into every primitive, 16 bytes each. The title's fourth
  parameter holds one number and three constants. The pixel shader never reads the depth of a
  corner position.
- *Fix.* When the outputs of such a pair exceed the reported limit, pipeline creation now keeps
  only the components the pixel shader reads (`Graphics/src/MeshInterfaceTrim.cpp`). It rewrites
  both SPIR-V modules at that point. Stored shaders and their keys do not change, and the
  pipeline journal goes through the same code, so the wait before the title should end as well.
- *Evidence.* The title's own mesh, paired with a pixel shader of the same layout that reads one
  component of the fourth parameter, drops from 35,840 to 31,232 bytes in the driver's estimate,
  which counts a little more than Metal. `spirv-val` accepts all 26 trimmed modules. Translated
  to C++, trimmed meshes write the same values as the full ones, and six trimmed pixel shaders
  return the same results for 20,000 random inputs each.
- *Open.* The log does not contain the title's pixel shader. The `[mesh-interface]` line of the
  next run lists what it reads. The drawing test needs a GPU: llvmpipe crashes on these meshes
  with and without the change.

**The scene after the large pixel shader needs a larger mesh (December 24, 2026, 23:06, user log of player `cfeb4764`).**
The release of idle memory works on the phone. 45 seconds into the run the app used 5,469 MB
instead of 6,604 MB, and 2.1 GB were left when the run ended. The driver released 854 MiB of
unused images and 334 MiB of unused buffers. The next scene then stopped the run after about
57 seconds: `barycentric emulation on the mesh path needs 36864 bytes of mesh output memory,
the device allows 32760`.

- *Cause.* The limit MoltenVK reports is Metal's shared memory. Since the MoltenVK change of
  this build, mesh outputs do not use shared memory, so the number no longer describes a limit.
- *Fix.* For a mesh program paired with a pixel shader that reads barycentrics, the driver now
  allows as much output on MoltenVK as the reported components permit. Only the keys of these
  programs change. All other stored shaders stay valid.
- *Evidence.* The request from the user's log fails the same way on Linux. With the new limit it
  compiles, and its Metal translation keeps only 12.5 KiB in shared memory. The mesh the phone
  drew in the 20:36 run holds about 30 KiB of output: a rebuilt version with three instead of
  four values per vertex needs 41,616 bytes of shared memory without the MoltenVK change, and
  Metal reported 41,624 for it.
- *Open.* Apple's 2022 talk on mesh shaders names 16 KB as the largest mesh. The phone accepted
  30 KiB. It refused 36 KiB in the next runs, see above.
- *Heap.* The breakdown shows 900 to 1,035 MB of heap, mostly in blocks of 1 to 32 KiB, and half
  of it compressed because nothing touches it. This is most of the unexplained memory.
- *Copies.* `[storage-pairs]` shows the title placing several 1920x1080 images in the memory of
  one 3840x2160 image within a frame. Each change of use writes one image back and reads the
  other, about 130 MiB per frame, although the old content is probably never read again.

**PRAGMATA ended without a message near the memory limit (December 24, 2026, 21:22, user log of player `0eafecda`).**
The user reports this as about the tenth run. The pipeline journal grew from 79 to 200
pipelines in those runs. The replay built all of them in 162 ms before the title went on, none
was refused, and the large pixel shader that ended the earlier runs is among them.

- *How it ended.* After about 72 seconds the log stops in the middle of a scene change, without
  a signal, an exit or a driver error. The last sample shows 7,387 MB in use and 804 MB left.
  The title then mapped 261 MiB more and prepared 11 new shaders. This fits iOS ending the app
  at its memory limit, but no system report confirms it.
- *What holds the memory.* 3,430 MiB are the title's own memory, 1,767 MiB storage images,
  362 MiB idle buffers and about 300 MiB other device memory. About 1.4 GiB are not device
  memory and are unexplained. They grew from about 1.0 GiB in a minute. The dispatch cache is
  about 223 MiB of them.
- *Fix.* On iOS the driver now keeps 768 instead of 384 MiB free, limits the dispatch cache to
  64 MiB, and below 2.5 GiB releases images unused for 120 presents, buffers unused for 2
  seconds and unused heap pages. Buffers and dispatch cache alone are about 450 MiB in this log.
- *Evidence.* New tests cover the image and buffer release (used, noted, pending and idle ones)
  and the memory threshold. The heap release is an Apple function and has not run anywhere yet.
- *Next.* Version 20 of the tweak writes a breakdown of the app's memory by kind, the highest
  use so far, and one line per second when little is left. The driver lists its storage images
  by kind (`[storage-images]`) and the images that force each other to be copied
  (`[storage-pairs]`).

**Metal's compiler ended on a large pixel shader (December 24, 2026, 20:36, user log of player `79670fd6`).**
The player with the MoltenVK change opened, reused its stored shaders and drew two mesh
draws. The heavy scene ran at 12 to 13 frames per second, the user saw up to 16, and no
`[keywaits]` line is left. The run stopped after about 90 seconds:
`Render pipeline compile failed … XPC_ERROR_CONNECTION_INTERRUPTED`.

- *Cause.* The pixel shader has 194,277 SPIR-V words. Metal compiles in a process of its own,
  which ended after 11 seconds. The app was not out of memory (7,470 MB in use, 721 MB left),
  but the phone had only about 0.2 to 0.6 GB for everything else. A large shader that failed
  in the game before compiled in 7 seconds in a test before the title started. That the
  compiler ran out of memory fits this, but no system report confirms it.
- *Why trying again failed.* The two repeats of the tweak came 2 seconds apart and failed at
  once, which fits a pause iOS makes before it starts an ended process again.
- *Fix.* The driver now releases idle images and buffers, before a large pipeline when little
  memory is left and after a refusal, waits 12 seconds and tries twice more. It first records
  the refused pipeline in the pipeline journal. On iOS the journal is now built before the
  title gets the device, when the app uses about 0.5 GB (0.46 seconds for 79 pipelines
  in this log), and pipelines refused there are built again one at a time.
- *Evidence.* `agc_driver_pipeline_journal_refused` refuses pipelines on purpose, for draws and
  dispatches: retries off, success at a later try, refusal at every try, replay at the next
  start, refusal during the replay. Not tested on a phone. Whether the released memory is
  enough within the same run is open. The next start does not depend on it.
- *Next limit for speed.* See the speed task in [the task list](DEVELOPMENT_TASKS.md).

Version 19 of the diagnostic tweak leaves refused pipelines to the player and no longer
switches `APS5_PROVEN_OVERWRITE` on and off, which showed no clear gain.

**First mesh draw refused for its shared memory (December 24, 2026, 19:50, user log of player `59d9ef08`).**
The new player ran for about 220 seconds with MoltenVK 1.4.3 and mesh shaders. Metal
refused the first mesh pipeline, which ended the run in the scene that needs it:
`Threadgroup memory size (41624) exceeds the maximum threadgroup memory allowed (32768)`.

- *Cause.* SPIRV-Cross keeps a copy of every output of a mesh group in shared memory
  until the group ends. The recompiler's programs do not need it: each thread writes only
  the vertices and primitives of its own lanes.
- *Fix.* [`localize_mesh_outputs.py`](../../tools/ios/localize_mesh_outputs.py) changes
  SPIRV-Cross for the MoltenVK build. When every output index is provably the thread's own,
  the outputs stay in the thread's memory. Otherwise the translation is unchanged. A group
  of 128 vertices and 128 triangles with eight parameters needs 16 bytes instead of 20,624.
- *Evidence.* 16 generated mesh programs (wave32 and wave64, triangles, lines, points,
  layers, viewports, clip and cull distances, the values of the three vertices) were
  translated both ways, compiled as host programs with one host thread per invocation, and
  wrote the same vertices, primitives and indices. A program with an unprovable index
  translates as before. No Metal compiler or Apple GPU has seen the result.
- *Not covered.* The title's own shared memory (LDS) and the staging for vertex values still
  have to fit in 32 KiB together. A refused pipeline now logs its shaders and group sizes.
- *Speed.* The heavy scene ran at 6 to 10 frames per second. One small program, which fills
  DCC keys with a value it reads through pointers, caused 39 to 85 ms of waiting per frame,
  almost all of the waits for unknown keys. The driver now recognises it as a fill. The
  same programs took twice as long at the end of the run as at the start (one rose from
  5 to 11 ms), so the phone throttled after rebuilding all shaders.
- *Memory.* 7,552 MB in use, 639 MB left. About 1.8 GB are storage images.

The shader recompiler's sources and the reported device limits are unchanged, so the
shaders this run stored (about 3 GB) stay valid for the next player.

**One lane per invocation more than halves PRAGMATA's GPU time (December 24, 2026, user log of version 18).**
The user ran version 18 of the tweak with the libraries of Release 3. The phone passed the
check of its thread groups (16,384 threads, none wrong). The run ended at the same mesh
shader stop, about 110 seconds after the heavy scenes began.

- *GPU.* In scenes with the same passes per frame, the GPU worked 72 to 87 ms per frame
  instead of about 177 ms. The menus ran at 60 frames per second instead of about 37.
  About ten compute programs keep two lanes, because a branch that differs between
  threads surrounds a barrier.
- *Frame time.* A frame took 150 to 170 ms instead of 207 ms. Now the GPU idles for about
  half of it, so waits and processor work are the limit.
- *Processor clock.* The driver translated all shaders again for the new form, which kept
  four cores busy for 95 seconds in the menus. The fast cores then fell from 4.3 to 1.5 GHz,
  most likely from heat. The next start reads the shaders from the cache.
- *Memory check of prepared dispatches.* On the asynchronous queue, the check that a
  prepared dispatch still matches guest memory took 8 to 9 ms per dispatch, about 45 ms
  per frame, and the main queue waited for it. It made one system call for each of the
  captured pieces, thousands per dispatch. The other checks already read whole pages.
- *DCC keys.* The recording thread still waited about 55 ms per frame for a writer of DCC
  keys whose value is not known.
- `APS5_PROVEN_OVERWRITE` made no measurable difference over ten changes and stays off.
- The app used 7,427 MB at the end, with 764 MB left.

Prepared in the source, not built: both checks now share
[`CompareCapturedRun`](../../core/libs/prx/libSceAgcDriver/Execution/src/Driver/Memory/CapturedRun.cpp),
which reads each page once (16 KiB on Apple devices). The `[keywaits]` profile lines also
print the code of each unknown writer, up to 128 words, so its value can be recognized.

**First player build on the Mac stops at a typing error (December 24, 2026, user screenshot).**
MoltenVK with mesh shaders and FFmpeg built. The libraries stopped at step 3,281 of 5,719:
`VideoOutDriver.cpp` read `SDL_DisplayEvent::data`, which is named `data1`. The line dates
from December 16, and no Apple build had compiled that library since. It is fixed. All 28
library, runtime and converter sources changed since then now compile on Linux.
`Player.mm` and the Apple-only code can be compiled only on the Mac. The build now
continues after an error, so one run lists all of them.

**Where a PRAGMATA frame goes, and one lane per invocation (December 24, 2026, user log of version 17).**
The run ended after about 80 seconds at the same mesh shader stop, with 7,319 MB in use
and 872 MB left.

- *Speed.* The menus and logos ran at about 10 frames per second. The scene before the
  stop took 207 ms per frame, of which the GPU worked 177 ms and idled 30 ms. The
  processor used about one core. So the GPU is the limit in this scene, unlike in the
  version 15 run.
- *GPU.* A sampled frame of about 165 ms holds about 95 ms of compute, 19 ms of drawing
  and 16 ms of copies between images and guest memory (about 330 MB). Four programs need
  50 ms. One compute program has 211,626 SPIR-V words. A cached one with the same
  structure, probably the same program without native 16-bit floats, has 1,302,585.
- *Cause found by reading the code.* On the phone each invocation of a wave64 compute
  program ran two of the title's lanes, which doubles code and registers. MoltenVK cannot
  promise a subgroup width, so the driver did not use its form with one lane per
  invocation.
- *Idle time.* The thread that records draws waited about 110 ms per frame for writers
  of DCC keys (55% of its samples in `WaitForKeyWriters`), twice per frame, because the
  driver does not know which value they store. Showing a frame waited another 21 ms for
  the display buffer's keys, which the driver usually stores itself.

Prepared in the source, not built: the driver measures the subgroup width at startup and
uses one lane per invocation when it is 32. It shows a frame without that wait when it
knows the value of the display buffer's keys. The `[keywaits]` profile line names the
program behind each other wait for DCC keys. Version 18 of the tweak gives the installed
libraries the same width and alternates `APS5_PROVEN_OVERWRITE` every 10 seconds, which
drops image contents that a compute program is proven to overwrite. Neither has run on a
phone.

**PRAGMATA has sound and reaches a scene that needs mesh shaders (December 24, 2026, user report and log).**
With version 16 of the tweak both sound streams opened and the user heard the game. The
game ran for about 155 seconds at 6 to 10 frames per second and then ended.

- *Tenth stop.* A draw on the geometry path has a pixel shader that reads the values of
  the triangle's three vertices. The driver can provide them only with
  `VK_EXT_mesh_shader`, which MoltenVK 1.4.2 lacks, and stopped with that message. The
  geometry path itself needs the extension too, so the scene cannot be drawn without it.
- *Memory was not the cause, but it is close.* The app used 7,787 MB and iOS allowed 404
  MB more. The game had mapped about 3.6 GB of that. The driver took the whole 8,192 MB
  that Metal reports as its budget, without regard to the game's own memory.
- *Not only the GPU limits the speed.* In the version 15 run a frame took 140 to 180 ms,
  of which the GPU worked 88 to 96 ms. The entry below calls the GPU the limit; the rest
  of the time is not explained yet.

Prepared in the source, not built:

- MoltenVK with mesh shaders, built from fixed sources
  ([`build-moltenvk.sh`](../../tools/ios/build-moltenvk.sh)). Two mesh programs of the
  driver's tests translate to Metal with it, with and without the vertex values. No
  Metal compiler or GPU has seen the result.
- The driver's memory budgets follow what iOS still allows the app, so its texture and
  image caches shrink before the app is ended.
- `bash "$HOME/recompilex-build.sh" player` builds the whole player on the Mac.
- Version 17 of the tweak raises the priority of the driver's threads
  (`APS5_THREAD_PRIORITY=high`) and of the game's, and records where the time goes.

**Native 16-bit floats make PRAGMATA three times as fast; the cause of the silence (December 24, 2026, user report and log).**
With version 15 of the tweak the driver used the phone's 16-bit floats.

- *Speed.* The GPU needed 81 to 96 ms per frame in the logos and the opening video,
  instead of 258 to 282 ms. The user reports 6 to 8 frames per second. No shader failed
  to compile. In the last windows a sampled frame of about 90 ms divides into about
  40 ms of compute, 25 ms of drawing, 10 ms of copies between images and guest memory
  and smaller parts.
- *No sound: a second stream cannot open.* The game creates two `sceAudioOut2` contexts.
  The first has one port of two channels and gets the phone's output. The second has the
  main port with twelve channels, and SDL refuses it: `Audio device already open`. SDL
  marks CoreAudio on iOS as a driver with one default output and allows one stream on
  such a driver. The trace shows that the main mix does carry sound for about six
  seconds. SDL is now patched for iOS, where each stream has an audio queue of its own.
- *Correction.* The earlier entry names the mixer jobs of `libSceAcm` as the likely cause.
  The game did not call them in this run.
- The run ended when the user quit. It did not reach the secure connection, so the
  certificate list is still untested.

Version 16 of the tweak removes the limit in the installed library. It is tested on the
host and against the code of that library, not on the phone. The player now keeps its
shader cache in the app's caches folder, so an app update no longer deletes it.

**PRAGMATA runs for almost six minutes; no sound; ninth stop (December 24, 2026, user report and log).**
With version 14 of the tweak the game went past the settings screen and stopped after about
340 seconds.

- *16-bit floats are exact on the A20 Pro.* All 143,363 results of the tweak's own
  measurement match. The driver did not learn this: the tweak looked for the driver
  library by the name `sceAgcDriverAcquireRazorACQ`, which is in the symbol table of the
  library but not among its exports, where NIDs replace such names. The run therefore
  used the emulation again, at 258 to 282 ms of GPU time per frame. Version 15 finds the
  library by its file name.
- *The stop.* `SSL: cannot open the system CA list`. The game opens a secure connection,
  and libkernel finds no list of root certificates on iOS. The packaged player now
  carries one, and version 15 of the tweak supplies one for the installed player.
- *No sound.* The game mixes its sound with `sceAcm_Panner` and `sceAcm_ConvReverb_SharedInput`.
  `libSceAcm` encodes these jobs and does not run them, so their outputs keep what they
  held before. That is the likely cause. It is not proven: no run has traced the audio
  output. The upstream project does not run them either (`e5c728b7`). Version 15 logs
  what the game passes, because the format of the parameters and gains is unknown.

**PRAGMATA plays its opening video and reaches its settings screen (December 24, 2026, user report and logs).**
With version 13 of the stop-report tweak the video started, delivered pictures and was
closed by the game. The player then quit from the settings screen after 203 seconds.
The converted video callbacks were therefore the cause of the eighth stop.

- *Speed.* The driver spent 264 to 288 ms of GPU time per frame before the video, about
  3 frames per second, and 412 to 507 ms from the video on, about 2. The most expensive
  timed shader took 30 to 225 ms per use. Much of the time lies outside the timed
  ranges, so the split between shaders is not reliable.
- *`APS5_FAST_F32`.* The second run stopped after 140 seconds. The compute shader of
  4.6 MB failed in every way with 280 to 690 MB free on the phone. It has almost the same
  size in this mode (1,300,891 instead of 1,302,585 SPIR-V words), while the lighting
  shaders shrink from about 403,000 to 241,000. The run ended before a screen that could
  be compared, and nothing in it shows that the mode is faster.
- *Cause of the large shader.* It is emulated 16-bit float arithmetic: 3,218
  conversions to f32, 2,482 back, and 1,092 corrections for double rounding. The driver
  has a native f16 path, but MoltenVK does not report that `half` keeps denormals, so
  the path is off on every iPhone.

The source now measures f16 arithmetic on MoltenVK at startup and uses native f16 when
it is exact. In a test of 16 packed and 16 scalar multiply-adds the Metal source shrinks
from 101,903 to 20,987 bytes. The probe, both of its outcomes and the existing f16 tests
pass on llvmpipe treated like MoltenVK. Version 14 of the tweak makes the same
measurement for the libraries that are on the phone. Neither has run on an Apple GPU.

**PRAGMATA shows its first screens (December 24, 2026, user log and screenshots).**
With version 12 of the stop-report tweak the health warning and the publisher's logo
appeared, at about 2 frames per second. The app closed after 180 seconds, when the
opening video should have started.

- *The large lighting shader.* A copy that no cache could know compiled in 7.1 seconds
  before the game started, with the options that failed in the game. This supports the
  lack of memory as the reason. The game itself got its libraries and pipelines from
  iOS's cache.
- *A second large shader.* A compute shader of 1,302,585 SPIR-V words and 4.6 MB of
  Metal source ended Apple's compiler during the game, with 187 MB free on the phone.
  Compiled for size it worked, in 23 seconds, and its pipeline took 22 more. Trying it
  again unchanged failed within 4 ms, as before.
- *The end.* The log stops without a report, 2.5 GB below the app's memory limit, after
  the game mapped 21 MB. This fits the stored video callbacks that `762ab7c2` converts
  in the source and the library on the phone does not. It is not proven: iOS leaves no
  trace of such a stop.
- *Speed.* The driver measured 412 to 506 ms of GPU time per frame. The CPU use was 21
  to 23 percent. The game draws into 3840x2160 buffers although the driver reports a
  1080p output for this screen.

Version 13 of the tweak converts the callbacks of `sceAvPlayerInitEx` in the running
game, logs the video calls and can set driver variables. It is tested on the host only.
Two builds exist for the next run: both time the GPU work of every fifth frame
(`APS5_PROFILE_GPU_EVERY`), and one also sets `APS5_FAST_F32`. On the phone the startup
probe finds 537 of 5,472 results that differ from the exact denormal and NaN rules, so
every shader imitates them. How many of these are NaN payloads is not known.

**The unchanged shader compiles before the game runs (December 24, 2026, user log).**
With version 11 of the tweak, Metal returned the library and the pipeline of all the
first eight versions within 2 ms, including the unchanged source. That is too fast to
compile 2.4 MB, so iOS most likely had them in its shader cache from an earlier start
of the game, when the tweak had compiled them. The log shows one start only and does
not prove it. The run then stayed in the ninth version, compiled without optimization,
until the user quit; the time limit was only checked between versions.

The likely reason for the failure in the game is therefore memory: before the game
starts the app uses 30 MB, at the failure 5.5 GB. Others report a memory limit of the
compiler process, on macOS a soft limit of 500 MB, which counts when memory is short.
On the phone neither the limit nor the reason is measured yet.

Version 12 compiles the shader before the game and again when the game asks for it,
with a new comment each time so that no cache can answer, and logs the memory of the
whole phone. Both phases have a time limit that holds during a compile. It then gives
the game the library that worked. It is tested on the host only.

**The shader that ends Apple's compiler (December 24, 2026, user log).** Version 10 of
the stop-report tweak worked on the phone and caught it: the title's lighting pixel
shader, 403,348 SPIR-V words and 2.4 MB of Metal source, with 30,000 lines in one
function. The compute shaders built in the same run have up to 9,780 words. All five
compile settings failed, four after about 1.6 seconds and one within 5 ms, when the
compiler had probably not started again. Fast math made no difference.

Stock clang 18 compiles the same source on Linux with a stand-in for Metal's library:
10 seconds, 290 MB and 100,000 lines of LLVM IR in one function. The source is
therefore not malformed. Whether Apple's compiler meets a memory limit or a bug is not
known.

SPIRV-Cross writes `static inline __attribute__((always_inline))` before every Metal
function and ignores `DontInline`. The functions that `SpirvOutline` and the memory
helpers create for shared code are therefore copied back into the caller on iOS.

Of the shader's instructions, 253 blocks record a fault of the flattened resource
table, each with an atomic loop, and 1,427 flush a denormal. With those, the products
and the NaN rules in functions that are not inlined, and the three largest blocks in
functions of their own, the largest function falls to 21,000 lines of IR.

Version 11 of the tweak can compile versions of a shader before the game starts and use
the first that works. The versions hold the game's code and are not in the repository.
It is tested on the host only.

**Sixth stop passed on the phone, seventh stop is Apple's shader compiler (December
24, 2026, user log).** With the larger plan the gray start screen came within seconds
and PRAGMATA ran for 18 seconds. Area 0 now reaches 12.5 GiB, just past the 12 GiB of
the previous plan. The app used 5.5 GB and iOS allowed 2.6 GB more. The shader cache
had 3,702 hits.

The presenter thread then built a graphics pipeline whose fragment shader MoltenVK
could not compile: `Compilation failed due to an interrupted connection:
XPC_ERROR_CONNECTION_INTERRUPTED. This error occurred after multiple retries`. iOS
compiles Metal source in a separate process, which ended each time it tried this
shader. Whether it crashes or runs out of memory is not known, and the log does not
name the shader. Turning fast math off, which avoids one known crash of that
compiler on large fragment shaders, should not help: the game shaders ask for signed
zeros, infinities and NaNs, so MoltenVK should already compile them without it.

Version 10 of the stop-report tweak logs each pipeline's shaders, writes the Metal
source of a failed shader to the log and compiles it again with other settings. It is
tested on the host with a stand-in for Metal and has not run on a phone.

**The larger plan is converted (December 24, 2026, user log).** The plan had been in
the wrong folder. The next conversion found 837 cached objects and compiled three:
`Image.s`, which is assembled every time so far, and two C++ files, as expected for the
two places the plan changes. The game library's SHA-256 changed. RxProbe did not log the
converter's `memory plan` lines, because it kept at most one ordinary line per second.
It now always keeps them, and those about instructions without a translation. That
change is not built yet.

Each PRAGMATA conversion leaves about 2 GB in RxProbe's Documents: a 1.19 GB copy in
`RecompileX-Linked`, the IPA and its ZIP.

**The larger plan has not run yet (December 24, 2026, user log).** The test IPA works:
the arena ends at `0x7bcfac8000` and the host got 16 GiB. The game still used the
previous plan (area 1 at `0x7300000000`, the main pool at `0x7400000000`) and stopped
at the same request. The converter never reuses an earlier linked game, so the
conversion either did not run or did not find the plan in `Documents/MemoryPlans`.

The shader cache lies in the app's own folder (`shader_cache` beside the executable),
so every update of the app deletes it. This run wrote 3,883 entries again, about
3.4 GB, with no hits, while the run before it had 816.

**Fifth stop passed on the phone, sixth stop answered with a larger memory plan
(December 24, 2026, user log).** PRAGMATA ran for 155 seconds and showed its gray
start screen. It stopped when area 0 had no room for a block of 128 MiB: the game's
allocator returned address 0, and `sceKernelBatchMap` rejected it. The area spanned
12,180 of its 12,288 MiB, with 1,450 MiB mapped. Two reservations of 4 GiB took most
of it. The app used 4,956 MB of memory, and iOS allowed 3,235 MB more.

The host got half of the usable address space, 31 GiB, and the log shows it using
about 1 GiB. It now gets at most 16 GiB, so the game's part grows from 31 to 47 GiB,
and the [memory plan](RECOMPILER.md#memory-plan-for-one-title) gives area 0 31 GiB
instead of 12. The rule and the plan are tested on the host only. For the phone, a
test IPA carries Release 3's `libc.prx` with this rule changed in one instruction, and
the plan can be replaced in the `MemoryPlans` folder without a new RxProbe.

Four shaders fail because `v_permlanex16_b32` needs lanes that a host subgroup does
not have, and four because the device has no multisampled storage images. 104 were
left for their first use because they jump to a computed address.

**Fourth stop passed on the phone, fifth stop fixed in the source (December 24, 2026,
user log).** With the [memory plan](RECOMPILER.md#memory-plan-for-one-title) PRAGMATA
maps blocks at `0x7500000000` and `0x7300000000`, 367 MiB in all, and registers its
shaders. Areas 2 and 3 were not used yet. The game then stops at `0x554c39`:
`lock bts [rdi], r8` had no translation. The translator handled `bt`, `bts`, `btr` and
`btc` on memory only with a constant bit number. It now handles a register too, which
selects a word before or after the address. `rx_bit_strings` compares all four, with
and without `lock`, in 16, 32 and 64 bits, with the host CPU. This is not built or run
on the phone yet.

The conversion now logs every instruction without a translation, with its count.
Version 9 of the stop report tweak listed the same from the converted game: `lock bts`
and `lock btr` with a register, `adcx`, `vaesenc`, `vaeskeygenassist`, `cld` and
`monitorx`. The compiler drops code behind such an instruction, so the list can miss
their neighbours. The translator now has `adcx`, `adox`, all six AES instructions,
`pclmulqdq`, `crc32`, `movntss` and `movntsd`. `cld`, `emms`, `clflush`, `clflushopt`,
`monitorx` and `mwaitx` do nothing, which their definition allows for a program that
never sets the direction flag. `rx_crypto` and `rx_crypto_vex` compare them with the host CPU, except the
hints. Two functions for each of 1,119 intrinsics of GCC's headers for this CPU showed
what is still missing: the AVX2 gathers, `vpcmpistrm`, `vpcmpestrm`, `vpcmpistri`,
`vpcmpestri`, `vmpsadbw`, `vmaskmovdqu`, SHA, `pushfq`, `popfq` and `rdpmc`. No header
that the cache key covers changed, and another game's translation is unchanged.

The tweak also listed 828 imports. The libraries of Release 3 export all of them. Six
only stop the game, all for PlayStation VR2 controllers (`scePadVrController...`).
Functions that stop only in some cases were not searched completely.

PRAGMATA imports 17 functions of `libSceAvPlayer.native`. That library had the fault of
the third stop: it called the game's memory, file and event functions at guest
addresses. The source converts them now. `guest_avplayer_stored_callbacks` crashes on
the host without the conversion and passes with it. The library in the player IPA still
has the fault. `libSceNpWebApi2` and `libSceShare` take callbacks too, but never call
them.

`0x3c00000000` at `0x8b7e7b5` is not an address: the game stores its halves as two
32-bit values. The two other places that looked related, `0x1926302` and `0x1926515`,
pack sizes and physical offsets in one number. The plan needs no more changes there.

In the same log four shaders fail with `storage image multisampling is unavailable on
the target device`, and MoltenVK reports `mesh=0`. Neither stopped the game.

**Fourth stop explained (December 24, 2026, user log).** Version 7
of the tweak shows that PRAGMATA chooses its graphics addresses itself, from
constants in its code. One function registers four areas:

| Area | Address | Size |
| --- | --- | --- |
| 0 | `0x2000000000` | `0x1c00000000` (112 GiB) |
| 1 | `0x1d00000000` | `0x2ffff0000` (12 GiB less 64 KiB) |
| 2 | `0x1b00000000` | `0x200000000` (8 GiB) |
| 3 | `0x1ac0000000` | `0x40000000` (1 GiB) |

It maps blocks of 64 KiB or 4 MiB into them with `sceKernelBatchMap`. All 133 GiB
lie in the range iOS keeps unmappable. The space above `0x7000000000` ends at
`0x7fc7d68000`, 63 GiB in total, and also holds the game library, the host and the
rest of the guest's memory. Moving the areas is therefore not enough: they have to
shrink too. Replacing the constants by value is unsafe, because the same values are
used as bit flags: `0x2000000000` appears 72 times in the code. No general method
that fits has been found. The remaining method is a memory plan for this title, a
list of instruction addresses with replacement constants.

**Third stop fixed on the phone, fourth stop open (December 24, 2026, user log).** With
the `libSceJson2` fix PRAGMATA passes `Initializer::initialize`, starts its threads,
opens its window and creates the Vulkan device and a 2034x1398 swapchain. It then
allocates `0x2bcc00000` bytes of direct memory and calls `sceKernelBatchMap` for
`0x10000` bytes at the fixed address `0x2000000000`, called from `0x5cba5a`. iOS keeps
`0x1000000000` to `0x7000000000` unmappable, so the call stops the game. No reservation
in the log returned that address, so the game chose it itself. Version 7 of the tweak
logs where the address comes from, and leaves the signature check, which had answered
its question, to a separate thorough build.

**Third stop found and fixed, host-tested (December 24, 2026).** In the version 6
run all 290,527 signed pages of the game library match and every code page loads, so
the signature is not the cause. The last sample is inside
`sce::Json::Initializer::initialize`, called from `0x1923fce`, where the game passes an
allocator object. `libSceJson2` read the allocate method from the object's guest table
and jumped to the guest address, which is not executable. Mortal Kombat's
reachability callback failed the same way on December 18, where the crash report named
a code-signing kill inside `rx_guest_image`. The library now converts the allocator's
methods and the allocation functions of `AllocParamRtti` with `rx::GuestCallable`.
`GuestJsonStoredCallbacks` runs both paths on Linux with `APS5_RX_GUEST`: the previous
library jumps to the guest address and crashes, the fixed one passes.

**Failed diagnostic run (December 24, 2026, user log).** Version 4 of the tweak
stopped the game itself, so the run says nothing about PRAGMATA. It stood in for
`Aps5StartGuest_nid_no_patch` and looked for the original with `RTLD_NEXT`, which
on Apple searches only the libraries the caller was linked against. It also looked
for `libkernel.prx` through a symbol that is in its symbol table but not in its
exports. The log does show that import entries in `libc.prx` can be redirected and
that the exception port is accepted on the phone. Version 5 replaces no function
and exports none, a test checks that, and each symbol it looks up was checked
against the export tries of the released libraries. It has not run on a phone.

The player log also contains 16 duplicate SDL Objective-C class warnings
involving `libSceAgcDriver.prx` and `libSceAudioOut.prx`, which both link
`SDL2-static`. Dreaming Sarah prints the same warnings and plays. No SDL change is made.

The existing Preview 4 task is suspended. The
authenticated GitHub API shows the user-created prerelease draft at the
requested title/tag, targeting `405ab8039d5a3dbb6d85fa46dbbe037a1bb1ec39`.
Its body is empty and its only asset is `RxProbe-CURRENT-unsigned.ipa`,
29,046,299 bytes, with API-reported digest
`sha256:2ea4b03745aa57b22294eaa36d06e1e1efc28b1effffa7ff98c7caa236dd561a`.
The binary could not be downloaded through the available GitHub API tool, so
IPA/ZIP integrity, build provenance, architecture, toolchain, embedded player,
licenses and the actual checksum remain unverified. No build manifest,
conversion report, matching empty player or PRAGMATA screenshot is available
locally. The repository About description still has its previous text; the
browser session is signed out and no repository-description write tool is
available. The physical milestone is recorded as user evidence only.

User-reported measurements are kept distinct by attempt: the original full
compilation completed 839 jobs over 84,258.5 seconds and produced
1,298,573,720 bytes of object data before an older packaging bound rejected
the output. A later cache-recovery report recorded 838 verified objects, one
expected assembly miss, zero uncached C++ bytes and a 21.1-second compilation
stage. The final report gives a 1,189,381,848-byte library, 443,485,195-byte
IPA, 443,485,341-byte LiveContainer ZIP and a 32.9-second packaging stage.
Those stage figures are not a single-run timing. The documented translation
counts of 328,655 functions and 32,036,061 instructions are corroborated by
the earlier physical conversion record. The latest generated-source byte
count was not independently available, so it is omitted from release claims.

The Preview 4 draft is in
[`docs/releases/recompilex-preview-2026-12-23.md`](../releases/recompilex-preview-2026-12-23.md).
It is not a published release. Its user-facing description must not call
PRAGMATA playable. Dreaming Sarah and Mortal Kombat: Legacy Kollection retain
their previously demonstrated gameplay status. For the current PRAGMATA
runtime investigation, first identify why the branch target at the recorded
guest address is not translated or bridged; examine the 16 duplicate SDL
class warnings separately without assuming they caused the stop.

## Historical conversion and recovery record (superseded where noted)

- **PRAGMATA conversion and physical cache reuse (user-reported).** On iOS 27.3 through LiveContainer, the earlier attempt completed 839 compiler jobs in 84,258.5 seconds, produced 1,298,573,720 bytes of object data, and linked in 1.2 seconds. Packaging failed with “game library size is outside the supported bounds.” That build was `799a2775790c162f12b1b87c0709e74cf144f603`; its linked `Game.dylib` size was not supplied. `Documents/ConvertCache/PPSA02530` remains backed up (about 1,701 items / 1,189,971,602 bytes); no linked dylib was found there. On integrated revision `6cbfb6ef95f56034d9a7ea962a9f56afbe7580f8`, the later physical preflight found 838 verified object hits, one expected assembly miss and zero uncached C++ bytes. Translation took 51.8 s, compilation 21.1 s and linking 1.2 s. The app then force-closed at `preserve linked output…`; no `Documents/RecompileX-Linked` directory or actual linked-library size was reported. The newest interrupted attempt was recovered by the journal. Cache compatibility is now physically confirmed for those 838 objects; the preservation cause remains unknown.
- **Preservation-stage source audit (focused implementation; physical cause unconfirmed).** In source revision `6cbfb6ef95f56034d9a7ea962a9f56afbe7580f8`, `ConvertGame` repeated `InspectBase` after native linking but before `PersistLinkedGame` created the recovery directory. The same base had already been inspected during the initial base stage. The repeated inspection parses ZIP central records and inflates bounded app metadata/executable entries (the metadata limit is 64 MiB), not the linked dylib. The correction reuses the inspected framework-name vector and does not retain the base Info.plist buffer through the long conversion. Before preservation, it logs the actual linked file size with checked 64-bit conversion. `PersistLinkedGame` checkpoints source size, Mach-O metadata/hash validation, base IPA hashing, bounded copy, copied-file hash, manifest sync and publication; copy progress is recorded every 256 MiB and cancellation is checked during the 1 MiB buffered loop. `InspectGameLibrary` reads a 32-byte header, load commands and export trie each bounded by the 64 MiB metadata policy, then hashes in fixed chunks; no whole-library allocation exists on that path. The absent recovery directory is consistent with termination before entering `PersistLinkedGame`, but no detailed pre-fix substage record exists, so this is not a confirmed root cause. Compiler job diagnostics also now identify the source after `-c`, skipping option operands such as `-I <image-dir>`; the previous report could label the assembly job as C++/`-I`.
- **Packaging limit correction and linked-output preservation (local host validation; iPhone retest pending).** `GameArtifactStreamLimits` raises the app's member ceiling from the old 1 GiB default to the lesser of its 3 GiB aggregate expansion policy and ZIP32's reserved-sentinel-safe 4,294,967,294-byte maximum; aggregate expanded content remains 3 GiB and the archive wire-format ceiling remains 4,294,967,294 bytes. It does not remove archive bounds. A ZIP32 stored wrapper also cannot carry ZIP64 sizes. The packager still requires the unsigned RecompileX base, validates the ARM64 iPhoneOS `MH_DYLIB`, `@rpath/Game.dylib`, required exports, framework/system dependencies, load metadata and archive records, then verifies IPA and stored ZIP contents/hashes. Ad-hoc library signatures are permitted because LiveContainer re-signs the library; signed/provisioned base apps are rejected. Current parser ceilings are not a claim about LiveContainer or iOS installation-size limits. The newly created linked recovery copy is inspected and hashed before publication under `Documents/RecompileX-Linked/<attempt>/Game.dylib`; its manifest records the base IPA SHA-256. It is no-overwrite and separate from compiler cache. In-app cleanup now preserves direct paths under this recovery root. Host synthetic fixtures verify >1 GiB-profile selection, actual-size diagnostics above the 3 GiB bound, linked manifest hashes, no-overwrite and packaging from the retained output. The actual PRAGMATA library size is not available, so no artifact size comparison is claimed yet.
- **Non-destructive cache preflight and user authorization (host-tested; prior physical result available).** Before compiler jobs, the converter reports verified cache hits and every miss reason (missing object, missing/malformed digest sidecar, wrong Mach-O type, digest mismatch or status/read error). The published object identity material and `recompilex-object-cache 1` version are unchanged; inspection does not delete or rewrite prior entries. The app asks before substantial uncached work: multiple C++ misses, at least 64 MiB aggregate uncached C++, an individual C++ unit at least 8 MiB, at least 100,000 instructions or a function at least 16 MiB. The user reports that integrated revision `6cbfb6ef95f56034d9a7ea962a9f56afbe7580f8` validated 838 object hits, one expected assembly miss and zero uncached C++ bytes. The backed-up cache itself is not mounted in this workspace.
- **Pause/resume and journal recovery (host-tested; Apple UI not compiled here).** Pause is persisted immediately, takes effect at translation function checkpoints and stops further compiler-job admission while active in-process compiler calls finish. Linking pauses at stage boundaries; packaging checks pause in its streaming progress callback. The `Resume Conversion` button resumes an in-process pause, or after app restart/reboot/update reopens the local game-folder and base-IPA pickers and starts a cache-validated recovery attempt. Exact translation-stage resumption is not implemented: translation is repeated, and an interrupted active compiler job repeats unless its validated object was atomically published. Completed object entries remain reusable across compatible app updates. A successfully linked library is retained separately so packaging can be retried without compilation. The journal now chooses the newest attempt rather than allowing an older interrupted report to hide a newer terminal failure; it preserves bounded checkpoints/progress and reports whether terminal state was published and durable. UI refreshes the previous report when its contents or selected journal changes. No iOS physical pause/reboot test has been performed.
- **Current preservation regression validation.** The full `test-host.sh` run passed, including the 38-case game-package suite (with a 1 GiB+1 sparse ARM64 library interrupted after 256 MiB, then retried and fully hashed/manifested), 70 PKG tests, 18 cache tests, 30 orchestration tests, 16 link-input tests (one existing skip), 115 nested preflight cases (104 passed, 11 existing skips), the assembly/C++ source-argument regression and the remaining host groups. The dedicated 38-case game-package suite also passed ASan/UBSan with LeakSanitizer disabled. Strict GCC conversion-warning checks, `check_conventions.py`, `debt_fold.py --check`, shell syntax and `git diff --check` passed. Revision `6cbfb6ef95f56034d9a7ea962a9f56afbe7580f8` did physically validate 838 existing objects; this new focused correction has not been Apple-built or physically tested.
- **Measured performance work remains separate.** The latest run's 84,258.5-second compilation is evidence of a costly path, but no per-job journal or exact library size was provided here. No compiler optimization, LLVM pin, source-unit partition or cache-key change is included in the immediate recovery changes, protecting possible valid 799a277 cache hits. Diagnose the duration only after recovery has safely preserved and inspected the cache and a new report can identify hit/miss reasons and job timings.

- **Earlier native compiler termination report (superseded by the completed 839-job report above).** The previous physical run completed 12/93 jobs and stopped with Part0000 active after Part0064 took 3,757.7 seconds. That run's footprint and free-storage readings do not describe the later successful compilation/linking report. Preserve this history, but do not use it as the current conversion state.

- **First automated local-build preflight on the M4 Mac mini (user-reported, source `9f3e6edb8cf0f33eaccad48174df9a18cd42a06c`).** Launcher installation, `doctor`, LLVM cache validation and historical verified-baseline migration succeeded. The first automated local build stopped in the 30-test orchestration suite before an integrated Xcode build; two tests failed. The detached-worker test expected the Linux-only `require macOS` error, while Darwin correctly proceeded to the missing-origin error in its synthetic repository. The launcher test restricted `PATH` so `dirname` was unavailable, and the script then resolved its paths incorrectly. The regression now checks failure-state and lock-lifetime invariants without asserting an OS-specific message. `build-local.sh` derives its location with Bash parameter expansion and built-in `cd`/`pwd`, and uses a PATH-resolved Homebrew command before the standard `/opt/homebrew/bin/brew` fallback. The corrected orchestration suite passes 30/30; the full Linux host preflight passes 310 Python cases (298 passed, 12 existing skips), including 70/70 PKG tests. Shell/Python syntax, convention and debt checks pass. The M4 must rerun read-only preflight to establish macOS acceptance. LLVM, ccache, the migrated baseline and successful artifacts were not rebuilt or modified, and no integrated build started.
- **Unified local Mac mini build automation (portable implementation; Darwin execution remains pending).** Published in `72d4d3de30243a64ec68301c1df0641c088a4280`. The user reports a successful, artifact-verified integrated baseline at `1ef6d96957bd179e3a3ebc6d475b1315c4e8bcc9`, on an M4/16 GB Mac mini with Xcode 27.3 build 27C47, iPhoneOS SDK 27.3, and the existing pinned LLVM 18.1.3 prefix (83 ARM64 archives, 209 MB; cache key `75f29e98cd19016ac0b807f256a2510003fc7f14daf6721b0e27a9d3d4ccc6eb`). Its IPA SHA-256 is `b202ffbb0c34848a5f38741d0dd8a9dda7ccfcff0f780ec92e50ad6b73b18f7b`; its LiveContainer ZIP SHA-256 is `80e4e535bf5d3fd9fd3820c1c23fd9cd94a4ed6a97559122dcb7b43d5142b96c`. The maintained shell launcher initializes Homebrew, optionally imports the existing `recompilex-env.sh`, explicitly selects Xcode AppleClang, and preserves the one existing ccache directory with a 4 GB default. The LLVM rebuild path alone defaults to four LLVM jobs. The detached worker propagates its flock descriptor through stage subprocesses, so a surviving child retains build exclusion if the Python worker exits; process-based tests cover that case. A synchronized change to the orchestration module triggers an in-place `exec` handoff pinned to the fetched revision while carrying the same attempt ID and lock descriptor. Build publication records `verified` before atomically replacing the latest-success pointer, then `published`; a failed pointer replacement preserves the prior pointer, and a post-pointer state write failure does not reverse published success. The prior Mac baseline can be registered only by `migrate-baseline`, after full app provenance, source revision, IPA, ZIP and manifest verification; the command will not overwrite a different existing latest success or any baseline file. `log --follow` follows the pending-log to revision-log hard-link transition and stops on terminal state; interruption of monitoring does not signal the build. Preflight is rerun for each attempt because current identity validation covers source, SDK, compiler and dependencies together; no cross-attempt reuse is claimed. The dedicated orchestration suite passes 30/30 and the complete host preflight includes 70/70 PKG cases. The current Linux workspace cannot validate Darwin `flock`, Homebrew, Xcode, `caffeinate`, or macOS filesystem synchronization behavior.
- **Earlier PRAGMATA translation/compile checkpoint, superseded by the completed 839-job report above (user-provided, iPhone Duo/A20 Pro, iOS 27.3, LiveContainer).** This earlier report recorded 52.8 seconds translation, 0.7 seconds image generation, a 224,287,088-byte ELF, 328,655 functions and 32,036,061 instructions. It reported 5,902,705,266 generated bytes and a largest unit of 186,582,279 bytes. Compilation began with 35 misses and terminated before progress; its persistent journal recovered after relaunch. Its stage memory readings remain historical and did not establish compiler peak or a cause. The subsequent report confirms that a later attempt completed all 839 jobs and linked; it gives no updated translation metrics.
- **Compiler diagnostics and resource admission update.** Job records expose the Clang driver call, frontend/IR invocation, optimizer-pipeline setup callback, and successful compiler-instance release when observed. These boundaries do not time individual LLVM passes. A 15-second sample identifies active units and their last callback boundary. The first object is serialized; after any successful first job, 5 GiB available memory permits two ordinary workers and 7 GiB permits up to three, capped by the request and three-worker ceiling. Complex units and assembly run exclusively. The 8 MiB complexity-weighted target and checked storage estimate are documented in `RECOMPILER.md`. Verified iOS object/source cleanup occurs only after object and digest validation. This change is host-tested; embedded LLVM 18, Apple SDK and physical validation remain outstanding.
- **Whole-function compilation-unit targeting, measured on synthetic host fixtures.** A locally rebuilt GCC 14.2 host `rx` was run against original synthetic ELF code. On a 4 MiB executable/4,096 varied functions/4,176,486-instruction input, fixed 8-way output measured 65,930,364 generated bytes, 8,228,380-byte largest part, 2.913 s and 8,146,944 sampled RSS bytes; 64 KiB targeting emitted 65,983,803 bytes across 1,145 units, largest 185,105 bytes, 3.119 s and 8,015,872 sampled RSS bytes. Targeted inventory repeated byte-identically at 3.221 s/8,302,592 sampled RSS. On a 16 MiB executable/4,096 varied functions/16,759,398-instruction input, fixed 8-way output measured 259,027,161 source bytes, 32,444,676-byte largest part, 11.663 s and 20,787,200 sampled RSS; 64 KiB targeting emitted 259,176,856 bytes across 3,193 complete-function parts, largest 452,703 bytes, 12.456 s and 20,660,224 sampled RSS. Repeated targeted output was byte-identical. The larger fixture's maximum generated function was 452,656 bytes; a separate single-function case remained one 4,522,388-byte unit and was not split. The stripped synthetic unwind fixture discovered 256/256 functions. These are translator-only Linux measurements sampled at 100 ms; they do not measure Clang, objects, LLD, iOS memory or PRAGMATA code.
- **PRAGMATA large-executable report (user-provided, 2026-12-21 04:21:32 UTC; physical iPhone, iOS 27.3, LiveContainer).** The locally available PRAGMATA game folder was recognized; its `eboot.bin` is reported as approximately 220 MB. The base IPA with 416 frameworks was processed in 0.1 s, SELF unwrap completed in 0.8 s, and relinking completed in 4.6 s. All 1,654 NID references were processed. The UI then displayed `translate...` and the app ended a few seconds later without reporting translation completion, ARM64 compilation or native linking. No corresponding new iOS Analytics entry was observed. This does not identify the cause. Memory pressure is a leading hypothesis only; a native fault, assertion, stack exhaustion, overflow or malformed analysis state remain possible. PLT replacement messages around `0x8fc1e30`–`0x8fc1f60` are not established errors and do not justify title-specific patches.
- **First Mac mini integrated build and file-size portability correction (user-reported; source revision `f7102d6bcd9332511142872d24478e852ed961c6`).** The Mac host preflight passed, native recompiler CTest passed 4/4, and the Python host preflight passed 280 cases (269 passed, 11 skipped). Dense tests passed for a 220 MiB payload/1 MiB executable and a 64 MiB payload/32 MiB executable; dense 220 MiB guest-image streaming passed. Locally built LLVM 18.1.3 from pinned revision `c13b7485b87909fcf739f62cfa382b55407433c0` completed 2,515 reported build steps (283 host TableGen plus 2,232 iOS LLVM/Clang/LLD) in 14m43s; the installed prefix contains 83 static archives/209 MB and passed ARM64 checks. The full integrated build then failed at `tools/ios/convert/Convert.cpp:338`: `std::max(uint64_t, filesystem::file_size result)` deduced `unsigned long long` and `unsigned long` as different `_Tp` types. No IPA or physical PRAGMATA retest resulted. The correction adds checked normalization of filesystem sizes to 64-bit before aggregation and max comparisons, preserving error-code diagnostics and sum overflow checks; the ELF size reader and translation-output size reader use the same checked conversion. A regression explicitly instantiates `std::max` with a normalized source type distinct from `uint64_t` (selected as `unsigned long` or `unsigned long long` at compile time), and checks representable bounds. No LLVM pin, source-fetch/build script, or installed cache identity was changed. The new Linux tests and strict GCC checks pass; AppleClang/Xcode 27.3 compilation remains pending on the user's Mac. The next action is a local integrated IPA rebuild using the existing validated toolchain prefix, followed by physical PRAGMATA conversion testing; no remote build is authorized or needed.
- **Second Mac mini integrated build and task VM metric correction (user-reported; source revision `85303ca7c7716983818cbca5fee4a6ed11d6aa5c`).** The corrected revision passed the Mac host preflight, the 70/70 dedicated PKG sanitizer cases, generated iPhoneOS SDK 27.3 settings and revision-bound host stamp; it reused the existing LLVM 18.1.3 prefix. The integrated build began 2026-12-21 21:37:26 PST and stopped at 21:38:05 PST (39 seconds, exit 1). The sole reported error was `Main.mm:93`: `task_vm_info` has no `peak_phys_footprint` member. The previous `Convert.cpp` `std::max` diagnostic did not recur. Official XNU 11215.1.10 source for the iOS 18 generation exposes `ledger_phys_footprint_peak` at VM-info revision 3 and computes it through `ledger_get_lifetime_max` for the physical-footprint ledger when the requested input count reaches `TASK_VM_INFO_REV3_COUNT`; `phys_footprint` is revision 1. The implementation requests revision 3, gates each value on its own returned-count threshold, and reports the peak as a kernel process-lifetime physical-footprint peak. It never substitutes `resident_size_peak` and treats a negative signed ledger value or short result as unavailable. The separate RxPlayer current-footprint overlay now requests/checks revision 1. Free storage is also reported unavailable if Foundation supplies no value instead of formatting a fabricated zero. References: [XNU 11215.1.10 task_info.h](https://github.com/apple-oss-distributions/xnu/blob/8d741a5de7ff4191bf97d57b9f54c2f6d4a15585/osfmk/mach/task_info.h) and [XNU 11215.1.10 task.c](https://github.com/apple-oss-distributions/xnu/blob/8d741a5de7ff4191bf97d57b9f54c2f6d4a15585/osfmk/kern/task.c). A portable helper test covers query failure, short revision counts, valid zero/current values, valid kernel peak and invalid negative peak. A Mac preflight syntax-only check now compiles `Main.mm` for base, toolchain-only and full conversion/player-update defines plus `Player.mm`, targeting arm64 iOS 18.0 before any full build; this check does not link. This workspace has no Apple SDK/Xcode, so neither the new Objective-C++ code nor the syntax preflight has run here. No IPA was generated and physical PRAGMATA retesting remains pending.
- **Current implementation checkpoint — streamed large-file translation, host validated; Apple/iPhone validation pending.** `ElfImage::Load` maps the source ELF read-only and reads file-backed PT_LOAD spans on demand instead of allocating a contiguous buffer from the lowest to highest guest address. `ReadJumpImports` scans ELF dynamic metadata and relocations through bounded file reads without materializing `GuestImageLayout.bytes` before translation. The output-directory translation API counts source bytes first, then re-decodes and writes functions directly into compilation-unit files, releasing each function's decoded state instead of retaining all function definition strings and split-source buffers. Function and label address sets are compact sorted vectors; newly discovered functions merge in sorted batches rather than repeatedly inserting into the middle of the global vector. A differential test exposed and fixed a duplicate/unsorted label case for functions with both direct branches and indirect jumps; the streaming regression now checks indirect-dispatch case uniqueness. The Linux/reference API that returns a complete in-memory `SplitTranslation` remains for compatibility, but the iOS conversion route now uses the directory writer.
- **Measured host comparisons.** GCC 14.2/Linux. The previously reported 16 MiB ELF fixture (64 KiB executable, 512 functions, 63,486 instructions) remains byte-identical at 74,788,864 bytes/0.135 s before and 3,293,184 bytes/0.072 s after file-map/streaming changes. On a 64 KiB single-function fixture (65,530 instructions), the retained-`Decoded` baseline sampled 77,877,248 bytes RSS and took 0.205 s; a latest counter/redecode run sampled 2,916,352 bytes and took 0.113 s. Both emitted 4,523,453 source bytes; the earlier direct baseline/current file-hash comparison was byte-identical. The latest sample is about 26.7 times smaller than the recorded baseline, but `/proc` polling every 10 ms is sampled RSS, not kernel peak RSS. Dense executable workloads used original synthetic code with mostly NOPs plus calls, branches and indirect dispatch. Results were: 1 MiB executable segment/4,096 functions/1,032,190 instructions => 14,007,982 source bytes, largest source unit 1,708,337 bytes, 4,882,432 sampled RSS bytes, 0.698 s; 4 MiB/4,096/4,177,918 => 51,800,494 source bytes, 6,436,145 largest unit, 8,069,120 RSS bytes, 2.793 s; 16 MiB/8,192/16,744,446 => 204,262,830 source bytes, 25,454,897 largest unit, 21,741,568 RSS bytes, 11.256 s; 32 MiB/16,384/33,488,894 => 408,407,846 source bytes, 25,454,897 largest unit, 41,414,656 RSS bytes, 22.148 s; 64 MiB/32,768/66,977,790 => 816,697,878 source bytes, 25,454,897 largest unit, 79,343,616 RSS bytes, 43.847 s; 128 MiB/65,536/133,955,582 => 1,633,277,942 source bytes, 25,454,897 largest unit, 153,358,336 RSS bytes, 87.185 s (271,253,888-byte ELF); 220 MiB/112,640/230,236,158 => 2,807,112,630 source bytes, 21,878,801 largest unit, 270,786,560 RSS bytes, 157.304 s (466,217,344-byte ELF). These are dense-code translation fixtures, not representative PRAGMATA code or full compiler/linker runs. A 220 MiB-file test with only 1 MiB executable bytes remains a large-file test, not a dense-code result. Stripped ELF with synthetic `.eh_frame_hdr`/FDE discovery translated 256/256 functions; direct valid/invalid interior branch and indirect-dispatch checks pass. The streaming guest-image test assembled materialized and streamed fixture output to byte-identical objects, including BSS, TLS, sparse gaps and a relocation crossing the 1 MiB chunk boundary. All fixtures are synthetic and do not establish iPhone scalability or title compatibility.
- **Latest host and sanitizer validation.** `tools/ios/probe/test-host.sh` passed its full 310 Python cases (298 passed, 12 existing skips), including 70/70 dedicated PKG tests. The new C++ regression executables reported 9 translation-partition, 18 compilation-policy/activity, 7 ARM64 object-header and 8 cache cases passed, with strict GCC conversion-warning compilation. GCC 14.2 also passed strict `-Wall -Wextra -Wconversion -Wsign-conversion -Werror -fsyntax-only` checks for `Convert.cpp`, `Translator.cpp` and `main.cpp`. ASan/UBSan passed the same 42 new C++ helper cases and all 70 PKG cases with LeakSanitizer disabled. `python3 tools/check_conventions.py`, `python3 tools/debt_fold.py --check` and `git diff --check` passed. CMake/CTest could not run because CMake is unavailable; the LLVM submodule is not initialized in this workspace, so the modified in-process `Toolchain.cpp` was not built. No Apple SDK, AppleClang or Xcode is available here, so Objective-C++ integration and iOS link/package behavior remain unverified.
- **Resource-metric host coverage and Apple preflight (local portable validation only).** `TaskMemoryMetrics` tests cover failed Mach queries, a returned count shorter than the current footprint field, a count containing current but not revision-3 fields, accepted current/peak values, valid zero current footprint and rejection of a negative signed ledger value. The Mac-only syntax preflight uses Xcode's `clang++`, the iPhoneOS SDK and `arm64-apple-ios18.0` for `Main.mm` in three macro configurations plus `Player.mm`; it is syntax-only and does not replace Xcode build/link/package verification. No Apple SDK compilation was possible in this Linux workspace.
- **Persistent conversion diagnostics.** `ConversionJournal` now keeps separate bounded identity, rotating stage/progress, latest checkpoint, latest resource and terminal records. Payload limits total 384 KiB (one bounded atomic-replacement temporary may coexist); stage/checkpoint/resource sidecars survive progress rotation. The terminal state is a separate atomic record and does not depend on available journal space; write/fsync/rename failures remain visible and never claim durable success. Progress UI updates are throttled to 750 ms, journal progress to 1 s, checkpoints to 5 s, and resource samples to 15 s; stage transitions bypass those intervals. Recovery uses descriptor-relative, no-follow reads with per-file size caps and accepts only completed/failed/cancelled terminal states; malformed or missing markers classify as interrupted. It exposes the latest report through existing Copy/Export without replacing that report in the current app session. Host cases cover saturation/rotation, latest checkpoint/resources, completed/cancelled/failed states, an orphaned partial-publication temp, malformed terminal markers, symlink rejection and concurrent writes. Apple compilation/runtime behavior is unverified. A killed process can still persist only the latest successful checkpoint.
- **Previous priority sequence, superseded by the December 23 physical entry-point result.** At that checkpoint, P0 was large-executable ARM64 compilation and linking, and P1 was PRAGMATA runtime compatibility. PRAGMATA has now physically completed conversion, compilation, linking, packaging, installation, library loading and entry-point execution. The current P0 is resolving its startup branch. Graphics, audio, controller input, gameplay and save/load remain unverified. Further PKG extraction and its eligibility discrepancy retest are deferred; preserve the accepted inspector/extractor. On-screen controls remain deferred. Preserve the full `rxprobe-toolchain-ipa` workflow and every accepted integrated action/toolchain feature.
- **Exact work after `translate...`.** `ConvertGame` unwraps and relinks before translation. During the translate stage it logs ELF input and PT_LOAD sizes, read-only maps the relinked file, discovers functions (symbols or `PT_GNU_EH_FRAME`, then direct calls/jumps), parses bounded jump-import relocations, and runs `TranslateSplitToDirectory`: each function is sized through a counting stream, then emitted to disk-backed parts with another emitter run; each emitter decodes/analyzes/emits from mapped bytes instead of retaining every decoded instruction. The serialized translator does not use the requested three compiler jobs. Next, `WriteGuestImageFromFile` streams file-backed PT_LOAD ranges through a 1 MiB buffer and emits sparse zero ranges/fixups to `Image.s` and metadata to `Image.cpp`. Then in-process `CompileAll` compiles generated units/assembly with the configured 1–3 workers, caches completed objects, and in-process LLD links them before IPA packaging. The translation/image steps are now host-tested, but no large synthetic object compilation or LLD link was performed.
- **Remaining scalability limits and cache status.** Individual translation no longer retains a decoded instruction vector; memory still grows with branch-label candidates and global function/relocation metadata. Large indirect-jump dispatch tables can still produce huge source. `ElfImage` maps the input file read-only with demand-backed pages, and pre-translation SELF/relink buffers have already been released before compilation. In-process Clang still builds a per-invocation VFS and copies embedded headers; its allocations and destruction timing are unaudited at runtime without LLVM headers here. Compiled objects remain available until link, and verified cache publication duplicates objects onto the cache volume. The digest-backed cache is content/toolchain keyed and refuses malformed, changed or half-published objects; old digest-less cache entries are preserved but not reused. Linker input/object memory, object output size, native link peak, physical footprint during compilation and resumable translation remain open. See [RECOMPILER](RECOMPILER.md#large-executable-translation-and-current-limits).
- **Deferred PKG status.** Phase E's CNT `0x0100` structural-table rule remains physically accepted: the user reported 28/28 base records and 15/15 DLC records parsed, including public versions. Retail PFS remains unsupported. The latest 2026-12-21 04:17 synthetic extraction run extracted 4 files/264,955 bytes but failed a folder-input eligibility assertion; the later unified-validation correction is host-tested but not physically retested. Do not claim that correction is accepted, and do not initiate an extraction-only build.
- **Latest physical result — descriptor-anchored extraction succeeded; self-test eligibility reporting still needs device confirmation (user-reported 2026-12-21 04:17:32 UTC, iOS 27.3 / LiveContainer).** The app extracted 4 synthetic files and reported 264,955/264,955 bytes after parsing 6/6 records. Source SHA-256 `978485529ae58b6c9753a46b371b0b9e8e653efaf8c9b1d4b894548c9e5c70ba` and manifest SHA-256 `3eb8ad683182efe52cba230d80276c5f8b4d0a020b1b147fc64b138e58eeeb6b` verified. Directory structure passed and a later preliminary check reported candidate, while the extraction result showed folder-input eligibility false. Cleanup passed in 0.01 s. Available-process-memory samples were 8,572,139,728 bytes before and 8,570,452,176 after; they are point samples, not peak measurements. This followed the earlier 02:13 report where root-to-leaf opening of `/private` failed with EPERM. Individual extracted-file hashes were not included in the 04:17 report, so the complete self-test is not accepted.
- **Eligibility investigation and correction (host-validated; physical retest pending).** Both prior checks called the same `ValidateGameDirectoryInternal` on the published folder. Extraction passed the inspected CNT Title ID; the self-test passed pinned `PPSA00000`, which the earlier package inspection had already required. The validator sets `gameInputEligible` together with preliminary `Candidate`, so code review found no deterministic branch explaining the disagreement. A filesystem visibility or timing difference after promotion is possible but unconfirmed. The extractor no longer validates the published directory internally. Each consumer now validates once after the extraction transaction returns; the self-test uses that single result and checks candidate/eligibility consistency. Once extraction completes, all four expected file hashes are attempted before eligibility assertions are evaluated. A regression forces a title mismatch and confirms the self-test remains FAIL while still reporting all four successful file hashes. The actual **7. Convert Game** route passes the selected folder to `RxConvert::ConvertGame`; preliminary directory candidacy does not replace its full SELF and conversion validation. The complete host suite passed 280 cases (268 passed, 12 existing skips); the dedicated PKG suite passed 70/70, including ASan/UBSan with LeakSanitizer disabled, and GCC strict conversion warnings passed.
- **Cleanup hardening.** Recursive cleanup rechecks device/inode identity before removing entries. Scratch setup only removes an empty directory still matching the identity recorded immediately after creation, leaving a replacement untouched. Directory-stream wrappers close duplicated descriptors when `fdopendir` fails. Host regression coverage passes; Darwin/iOS-specific behavior remains unverified.
- **RxProbe plaintext self-test build compiled; final artifact verification exposed a flat-resource-layout mismatch (user-reported Apple build, source `78c34a8226001d140482bd49d388660ef2d8ca08`).** Xcode 26.6 / iPhoneOS SDK 26.5 completed ARM64 compilation and linking (`BUILD SUCCEEDED`); the compiled-app provenance and separately labeled non-installable recovery archive were reported verified. Final artifact verification then failed because the verifier expected `RxProbe.app/Resources/` while the actual IPA contains `Payload/RxProbe.app/RecompileX-Plaintext-CNT-self-test.cnt` and `Payload/RxProbe.app/RecompileX-Plaintext-CNT-self-test.cnt.selftest-manifest`. The user reports IPA ZIP/CRC integrity passed (28,969,315 bytes; SHA-256 `9a25e63d810492c6128128db24753fef31dc75ce6435c70548ef66d88b5ac6fb`), and both flat resources matched pinned size/hash checks: CNT 278,880 bytes, SHA-256 `978485529ae58b6c9753a46b371b0b9e8e653efaf8c9b1d4b894548c9e5c70ba`; manifest 466 bytes, SHA-256 `3eb8ad683182efe52cba230d80276c5f8b4d0a020b1b147fc64b138e58eeeb6b`. PlayerUpdate.zip and the five action labels were also reported present. At the artifact-verification stage this established successful compilation, not a validated IPA or completed physical self-test; the later device run is recorded below. The local correction makes the bundle-root resource layout authoritative for CMake, `NSBundle` lookup and artifact verification, and tests both missing/modified resources and permission/path inventory. CMake fixture generation can now explicitly replace stale build outputs during an incremental regeneration while the normal standalone generator still refuses overwrite. The recovered `.app` and archive were not available in this workspace; package-only recovery is feasible only if the user has retained the archive and it passes source-bound provenance verification. Keep the app's compiled source revision distinct from the verifier-fix revision. No additional build is needed if that recovery archive can be revalidated and package-only verification succeeds; otherwise the corrected integrated workflow may need one manual rebuild. No workflow was started here.
- **Earlier physical plaintext self-test run (user-reported, 2026-12-20 23:41:13 UTC; superseded by the exact follow-up diagnosis above).** The same source and manifest digests matched and all six records parsed, but extraction produced 0 files and cleanup passed. Its generic diagnostic named a missing/non-directory/symlinked ancestor without a component or errno. Available-process-memory point samples were 8,569,059,440 bytes before and 8,567,519,344 after, not peak measurements. At that time an Apple path alias was only a hypothesis; the 2026-12-21 report later pinpointed EPERM opening `private` during component traversal.
- **Paid-build reliability preflight implemented and Linux-validated (starting source `638c6c047d0c0a8233633eca67106a5649dc5ee7`; no provider build started).** The Codemagic 61/62 dedicated-test failure was a platform-dependent alias expectation, not an extraction failure. The preflight runs host tests, strict checks, deterministic fixtures and PKG sanitizers before LLVM preparation; on macOS it audits generated target-scoped Xcode settings. Its source-bound stamp skips only duplicate host tests. The pinned LLVM source fetch remains necessary because a restored prefix lacks `cc1as_main.cpp`. The earlier 02:13 physical report pinpointed the `/private`/EPERM component traversal issue; the 04:17 report confirms descriptor-anchored extraction then succeeded, with eligibility reporting still unresolved. Linux cannot validate Apple SDK behavior. No provider build was started.
- **Pre-correction expanded physical reports (December 20, 2026; retained for history).** The base and DLC were opened without copying and reported record `0x0100` at CNT-relative `0x3560`, flags `0x60000000` / `0`, and name offset 0. The base had 28 declared entries and 4 parsed; its table and record ranges were both `[0x7DD093560,0x7DD0938E0)` (896 bytes). The DLC had 15 declared and 4 parsed; both ranges were `[0x83560,0x83740)` (480 bytes). They reported metadata unsupported, version unavailable, signature `0x00`, and PFS payload unavailable. These diagnostics motivated the structural rule; the later physical runs above supersede them. Their available-memory readings were point samples, not peak measurements.
- **Current physical acceptance (user-provided; December 20, 2026).** The corrected CNT `0x0100` structural-descriptor handling has now passed read-only inspection on iPhone for both original local PRAGMATA packages. The base completed at 19:04:20 UTC: 33,905,156,566 bytes, 28 declared and 28 parsed records, version `01.200.000`, base-game classification, Title ID `PPSA02530`, Content ID `UP0102-PPSA02530_00-PRAGMATA00000000`, and 0.02 seconds. The DLC completed at 19:07:11 UTC: 1,124,227 bytes, 15 declared and 15 parsed records, version `01.000.000`, DLC classification, the same title ID, Content ID `UP0102-PPSA02530_00-PRGMATADLCDUPLEX`, and 0.02 seconds. Each report says the selected package was opened without copying. Both report `state=protected`, `metadata=protected`, `payload=unsupported`, signature mode `0x00`, and that public metadata is readable while the PFS layout is unsupported and no payload was extracted. Thus 43/43 declared table records parsed and both public versions were recognized. Available-process-memory point samples were 8,565,225,608 → 8,563,669,104 bytes (base) and 8,562,063,424 → 8,559,884,352 bytes (DLC); these are not peak-memory measurements. This establishes physical acceptance of the structural-descriptor correction and public metadata reporting only. It does not establish complete protected metadata access, authenticity, payload extraction, conversion readiness or gameplay.
- **Plaintext CNT extraction uses one transaction engine with two trusted application-directory anchors.** `Extract Plaintext CNT` opens the Foundation-provided Documents directory directly; `Test Plaintext Extraction` opens `NSTemporaryDirectory()` directly. Both pass retained descriptors and OS-provided identity paths. Descendants use descriptor-relative traversal and no-follow checks; publication is atomic and non-overwriting. The December 21, 04:17 physical report confirms the self-test extracted 264,955 bytes across four files. The final eligibility assertion failed despite a later preliminary candidate report. Source investigation found no deterministic branch explaining this; the revised extractor returns without doing a directory pass; each caller performs one post-return validation, and the self-test hashes all four files before reporting eligibility failures. Both self-test and manual Documents extraction must be retested before the full self-test is marked accepted.
- **Earlier physical PKG report (older diagnostic version; retained for history).** Before the expanded report exposed declared counts and entry details, the same packages were labelled malformed with four entries accepted and about 0.02 seconds elapsed. The base available-memory samples were 8,573,778,080 → 8,571,746,464 bytes; the DLC samples were 8,574,073,040 → 8,571,631,800 bytes. These earlier labels and counts were superseded by the expanded report and then by the accepted 43/43 result above; none were peak-memory measurements.
- **CNT record semantics and license review.** The pinned public format document in LibProsperoPKG commit `748eabf1b7d17819528cabf367d8e27109d8fce3` defines the CNT table as fixed 0x20-byte records, the header’s 0x18 field as the first-record offset, and ID `0x0100` as “Metas.” The independently authored Packwright `CntBuilder.cs` at commit `216d0b18968a1642db8bad326b2da3666bda6455` allocates the Metas entry as `entryCount × 32` bytes and writes its offset into CNT header field 0x18. Together these sources establish the exact full-table descriptor rule implemented here; this is a narrowly verified semantic, not a claim that arbitrary overlaps are valid or that every package version uses the same layout. Packwright is GPL-3.0; LibProsperoPKG is GPL-3.0-or-later. Their source code and runtime dependencies were not reused. RecompileX remains GPL-2.0-only with no added dependency.

- **Self-contained offline plaintext extraction self-test (resources, six-record inspection and four-file extraction physically exercised; complete PASS remains pending).** RxProbe contains the original 278,880-byte CNT and 466-byte digest manifest. On December 21 the user reports both pinned source/manifest hashes verified, 6/6 records parsed and 4/4 synthetic files extracted at 264,955/264,955 bytes, but the eligibility assertions disagreed and the report did not include each member hash. The revised implementation reports one validator result, every individual digest attempt and its diagnostic, and keeps preliminary candidacy separate from full conversion readiness. The synthetic `eboot.bin` is not a game input.

The remaining dated entries preserve what was known at each milestone. Their
contemporary “next”, “open” and “not yet built” phrases are historical
snapshots; later device evidence below supersedes them. Current priorities and
unresolved work are stated in the objectives above and `DEVELOPMENT_TASKS.md`.

- **First gameplay milestone achieved.** On December 15, 2026, the user reports physical iPhone Duo testing through LiveContainer with interactive Dreaming Sarah gameplay, graphics, music, sound effects and GameSir G8+ controller input. The supplied screenshots document a gameplay scene and the main menu. This validates interactive gameplay in the tested scenes, not a full playthrough, save/load persistence or broad title compatibility. The current P0 is large-executable translation scalability; full offline conversion remains the ultimate objective.
- **Unfolded black screen fixed and physically confirmed; December 18 preview published (December 18, 2026).** Codemagic build 12 of `b164fbe6` (Xcode 26.6 build 17F113, iOS SDK 26.5) produced `RxProbe-unsigned.ipa` `15ba021f…d8f933` (28,890,774 bytes) and the LiveContainer ZIP `7c2e16bd…44e0f4`, both matching the manifest; its `PlayerUpdate.zip` (`522c3b99…066f5e51`) holds RxPlayer `02378b0f…6046e` (169,536 bytes) with the active-scene windows, file games, removal and geometry logging, and RxProbe has **8. Update RecompileX**, the conversion cache, file-game install and `setjmp`. After **8. Update RecompileX**, the user reports RecompileX and its games fill the screen when launched unfolded, so the closed-landscape workaround is no longer needed. The user published the release as `recompilex-preview-2026-12-18` with this RxProbe and the unchanged December 17 RxPlayer base. Still open: adding a game as a file and Mortal Kombat past `setjmp` on the phone, and the PC route, whose player base predates the fix.
- **Games were never added as files; fixed (December 19, 2026).** After deleting Mortal Kombat from the library and converting it again (onto an IPA that already held it, reusing the conversion cache), the user found nothing in LiveContainer's Tweaks tab, and RxProbe ended with the import message and no "Could not add" line: it never saw a Tweaks folder. LiveContainer's `LCBootstrap.m` sets `LC_GLOBAL_TWEAKS_FOLDER`, but `TweakLoader.m` reads it and calls `unsetenv` in its constructor, before RxProbe or the player run. Both now use `rx::player::LiveContainerTweaksFolder()`: the variable if still set, otherwise `LC_HOME_PATH/Documents/Tweaks` if that folder exists. Host test `rx_livecontainer_tweaks`. Confirmed with Codemagic build 16 of `d57aa48b` (RxProbe IPA `25390ee8…ac40`, ZIP `e75a1612…0d96`, player `70ada313…334c`): converting Mortal Kombat again wrote `RecompileX-Game-PPSA28068.dylib.disabled` and its JSON to LiveContainer's Tweaks folder (shown switched off in the Tweaks tab), and after **8. Update RecompileX** the library listed the game and it started (user, 5:43 PST). Starting it then failed `dlopen` with "missing code signature": LiveContainer does not sign switched-off tweaks when an app opens, contrary to what the docs assumed. After the user tapped the signing button in LiveContainer's Tweaks tab (game left switched off), the game started (5:47 PST). RxProbe's message, the player's load error and the guides now give that step; the strings need an RxProbe build. Release 3 uses build 16 with the step in its notes.
- **Display modes confirmed on the iPhone; release 3 prepared (December 19, 2026).** Codemagic build 15 of `908b8e82` (RxProbe IPA `fbd1b18e…b0a5`, LiveContainer ZIP `681017a9…dec26`, RxProbe executable unchanged at `12d67254…0516`, player `8f4a665b…0889`), applied by **8. Update RecompileX**: at 3:57 PST the user reported that Fit, Fill, Stretch and Zoom work. Release 3 (suggested tag `recompilex-preview-2026-12-19`, published by the user) pairs this RxProbe with the empty player base `d6e9e080…e688`, which carries the phone-tested libc and NpManager. At the user's request the base was repacked from `d6066a8f…22fc5` with only the ZIP file dates changed (December 19, 2026): all 437 members keep their names, order, permissions, method and contents, and converting Mortal Kombat onto either base gave the same 440 members.
- **Display menu shown but had no effect; fixed (December 19, 2026).** With the first RxProbe build carrying the display menu, applied by **8. Update RecompileX**, the user saw *Display: Stretch* in Dreaming Sarah's menu at 3:31 PST, but no choice changed the picture. SDL2's `UIKit_Metal_CreateView` makes the Metal view the window's root view, while the player looked for a Metal view inside the root view, so after 20 tries it gave up ("display: no Metal view"). The player now finds the Metal view anywhere in the game window and scales it within its superview, re-applying the transform when UIKit or SDL lays the view out. The log line names the two classes it used.
- **Mortal Kombat launches and plays; display modes added, host-tested (December 19, 2026).** Codemagic build 13 of `4f179194` (RxProbe IPA `0acee0aa…7a6e`, player unchanged at `02378b0f…6046e`) converted Mortal Kombat again using the conversion cache, and the user reports it launched and worked. `player.log` shows the game presenting 1920×1080 at 951×535 in a 951×669 window, mounting its save data and starting its worker threads until the user quit to the library. Next, at the user's request before on-screen controls: display options. The in-game menu now has *Display* with Fit, Fill, Stretch and Zoom (100–300%), saved per title and applied as a transform of SDL's Metal view (see [iOS](IOS.md)); `rx_display_mode` tests the scale math. `Player.mm` needs an RxProbe build, after which **8. Update RecompileX** installs it without converting. `create-ipa-library-baseline.py` and `replace-ios-library-in-ipa.py` now accept a player base without a game (at most one legacy `Game.dylib`), so the release base gets the phone-tested libc (`861068d8…`) and NpManager (`394cbd9c…`): swapping both into the December 17 base `c300178b…` gave `d6066a8f…22fc5`, its other 435 members byte-identical.
- **Mortal Kombat past the NpManager callback; SSE4a and `phminposuw` translated, host-tested (December 18, 2026).** With `libSceNpManager.prx` from `37c276ef` (SHA-256 `394cbd9c…142a39`) swapped into the user's IPA, Mortal Kombat runs past `sceNpCheckCallback`, starts six more worker threads and stops in `rx::Unimplemented` at guest `0x67c420` on `insertq xmm1, xmm0, 0x20, 0x18`, AMD's SSE4a bit-field insert. The user's converted library lists every untranslated instruction it holds: five `insertq` forms, `vphminposuw` and `int 0x41`. `insertq`, `extrq` and `phminposuw` (legacy and VEX) are now translated inline, so a reconversion recompiles only the parts that use them and reuses the rest from the conversion cache. `rx_sse4a` compares the recompiled instructions with a C reference (the Linux host has no SSE4a) and `rx_v_minpos` compares `phminposuw` and `vphminposuw` with native runs; all 13 recompiler tests pass and the generated code compiles for iOS.
- **Mortal Kombat past `mktime`; NpManager reachability callback fixed, host-tested (December 18, 2026).** With the `libc.prx` swap (`8142c07d`, SHA-256 `861068d8…290dcb`) in the user's RecompileX IPA, Mortal Kombat opens its `anims`, `particles` and `sprites` folders, starts more threads and then is killed by iOS with a black screen. The crash report (`EXC_BAD_ACCESS`, code-signing invalid page) puts the program counter inside `rx_guest_image`, called from `sceNpCheckCallback`: `sceNpRegisterNpReachabilityStateCallback` took its callback as `void*`, so the bridge passed the raw guest address and the host jumped into guest code. The parameter is now `NpReachabilityStateCallback`, which the bridge turns into a host thunk; the NpManager tests pass on Linux. A `recompilex-npmanager-library` Codemagic workflow builds only `libSceNpManager.prx`, and `replace-ios-library-in-ipa.py --library libSceNpManager` swaps it in without new exports.
- **Mortal Kombat past `setjmp`; `struct tm` overrun fixed in libc, host-tested (December 18, 2026).** With build 12 and a reconverted library, Mortal Kombat: Legacy Kollection presents at 2,670×1,878 unfolded, builds its graphics (four shaders that need multisampled storage images, which MoltenVK lacks, are skipped), starts its threads and then stops at guest `0x4e5a8f` calling `__stack_chk_fail`. Read locally from the user's own converted library: the function decodes a DOS date into a 36-byte `struct tm` right below its stack guard and calls `mktime` (`n7AepwR0s34`), and libc wrote the 56-byte layout back over the guard. Dreaming Sarah's `gmtime_s` and `localtime_s` buffers are also 36 bytes apart. libc now reads and writes only the nine fields of a caller's `struct tm`; the libc time tests pass on Linux, with a new guard test. The fix ships in `libc.prx`, so no reconversion is needed.
- The fifth targeted AGC artifact's first rendered frame and Vulkan instance/device/surface/swapchain initialization remain physically validated. MoltenVK 1.4.2 detected the Apple A20 Pro and Metal 4.0; the loader reported `VK_KHR_portability_enumeration` unavailable, left it disabled and successfully presented graphics. Game textures, audio, menus and fonts loaded. The earlier libc `RetainLocale` abort and `/savedata0/-saveindex` miss remain documented as prior diagnostics; they are not the status of the newly reported gameplay session.
- The December 17 roadmap transition described fully offline on-device recompilation as the next P0. The current P0 is now large-executable translation scalability from the user-provided local PRAGMATA game folder; Phases A–D remain completed milestones and Phase E inspection/extraction is deferred. Preserve the C++ reference backend, Linux conversion pipeline and separate RxPlayer; do not add JIT, an interpreter backend or conventional emulation.
- **Official branding physically validated.** The user confirms the official RecompileX icon and application display name are visible inside LiveContainer. The RecompileX artwork, 15 iOS icon derivatives, native RxPlayer bundle metadata and local unsigned-IPA branding utility remain integrated; the `RxPlayer` executable and bundle ID are preserved.
- **Official RecompileX website live (user-confirmed).** The user physically confirmed the published GitHub Pages homepage loads with official branding and the first gameplay milestone. The integrated routes remain homepage, converter, progress, history, badges and input mapper. Independent lightweight HTTP checks for all five public routes were attempted from this Cloud task but outbound connections were denied by the managed network; those checks are unverified here. Do not redeploy or pursue caching/performance work absent a correctness issue. On December 17, 2026 the homepage source (`website/`) gained a dated roadmap through Phase D (in testing) with a pending end-to-end entry, updated status wording and a Get started section linking the new user guides `docs/user/IOS-PLAY.md` and `docs/user/PC-CONVERT.md`; the README matches. Deployed the same day by the user-authorized Pages run #11 (`workflow_dispatch` on `main` at `4bcf8df9`, homepage input checked): the roadmap, Get started section and `/converter/` are live. Run #10 had skipped both jobs because the homepage input was left unchecked.
- Preserve LiveContainer compatibility and the shared IPA/ZIP artifact path. No game binaries, firmware, keys or private logs are included in the branding assets.
- Preserve LiveContainer compatibility and the shared IPA/ZIP artifact path. No game files or device logs enter GitHub or provider artifacts.
- **Ultimate acceptance objective — fully offline on-device Dreaming Sarah recompilation from original local PS5 files.** The acceptance run must begin with original local PS5 files and finish with newly translated native ARM64 code, a linked Game.dylib, branded unsigned IPA export, LiveContainer signing/import and interactive gameplay with graphics/audio/controller input, all offline and without a computer. Existing physical gameplay and the December 17 offline phone conversion begin from a game folder and are intermediate evidence, not the fresh-original-PKG acceptance. No clean original-PKG acceptance run has occurred. Current staged priority: P0 large-executable translation, P1 ARM64 compile/link scalability, P2 PRAGMATA runtime compatibility.
- **Phase A physically accepted (December 16, 2026).** RxProbe built on Codemagic (run 10, `cbbd3bc0`) generated fresh random ARM64 challenges on the iPhone, packaged each into an unsigned IPA/ZIP, and after LiveContainer import and re-signing each returned its value natively (`PASS`): 1239 (networking on), 13777 and 33277 (both entirely in Airplane Mode, user-confirmed). Details, hashes and limits are under "RxProbe build reliability audit" below. Phase B and the later Phases C–D were subsequently completed and accepted; this dated note is not a pending handoff.
- **Phase B physically passed (December 16, 2026, user-reported success).** `tools/ios/probe/GamePackage.*` streams an RxPlayer base IPA and a game library into a new IPA and LiveContainer ZIP with full validation, read-back verification and transactional output; RxProbe gains **4. Package Game**. On Linux it packaged the real 33 MB Dreaming Sarah `Game.dylib` into a 55 MB base in 2.0 s with a 13 MB peak resident size, byte-identical on read-back; 21 synthetic tests pass with `clang++-18` and `g++`. Codemagic run 11 built `fca60ee7` (Xcode 26.6, SDK 26.5; only the advisory duplicate `-lobjc`): IPA `dbc6b579244f8e7f1cc5b24441ad411ee90c4e61dfa382f581ad23e2b35d98f0` (123,522 bytes), ZIP `4c2ec7734a8d3a2992e20acf2ed1ad37b51b1080f01d9e85a7b130f7170f8a9b`, unsigned executable `2c2c16e663c516541b272096912a720d10c4c94fc231681a751bad47024b665e` (345,848 bytes). The recovery archive verified and extracted, the IPA and ZIP recheck to the provider's manifest (apart from the uploaded ZIP's name), and the downloaded `.app` matches. On the iPhone, RxProbe run 11 packaged `Game.dylib` (33,457,768 bytes, SHA-256 `0aa48a293a229bb9e94b77533489f9cacc4c8d81a479bf766f91af39f415a26a`, extracted on the phone from the user's known-good IPA) into the branded base `PPSA02929-RecompileX-branded.ipa` (438 members, 65,654,838 bytes, existing `Game.dylib` replaced in place) in 1.8 s. It produced IPA `55acc5dfbfa98434b5d4459a238676d6e3245bf41226a8d5ed43a2f194d43da1` (65,634,582 bytes, 438 members) and ZIP `620181e234651c730d8920558ef9e8e1aab9ac0ada1061a0a07314a9210be68d`. On Linux the IPA passes `zipfile` CRC checks, holds no signature or provisioning files, keeps bundle `com.recompilex.player`/`RxPlayer`, and its `Game.dylib` (mode 0755) matches the recorded SHA-256; the ZIP stores exactly that IPA. After LiveContainer import, with Airplane Mode on throughout, the user reports the game starts and runs; controller input was not tested in this run (no controller or on-screen controls at hand; it worked in the December 15 gameplay session); `player.log` shows the guest arena, game start, save data mounts, resource loading through `END C2 BOOT`, audio and shader cache activity. The base already carried a Dreaming Sarah library, possibly identical, so this run proves on-device packaging of a game-sized IPA rather than a library change. Remaining before Phase C: none required; a later run can package a library the base did not contain. Details in [iOS](IOS.md#phase-b-game-ipa-packaging).
- **Phase C step 1 implemented and host-tested (December 16, 2026): generated code needs no system headers.** With `RX_FREESTANDING`, the new `rx/Std.hpp` supplies the standard names the generated code uses from compiler builtins, and `Image.cpp` no longer includes `<cstdint>`, so the generated files need only the seven `rx` headers and no SDK, libc++ or clang resource headers. On Linux, Dreaming Sarah's 32 parts, `Module.cpp` and `Image.cpp` compile with `-nostdinc -nostdinc++ -DRX_FREESTANDING` at `-O1` for `arm64-apple-ios18.0` to objects byte-identical to the December 12 build with the Linux headers. The differential tests pass 10/10 both with their generated code built this way (`RX_TEST_FREESTANDING`) and normally. `convert_game.py` uses the new flags and `tools/ios/host-headers` is removed. At this dated step, Apple/device validation and later Phase C steps were still pending; subsequent completed build and device evidence supersede that snapshot. See [iOS](IOS.md#phase-c-on-device-compilation-and-linking).
- **Phase C step 2 implemented and host-tested (December 16, 2026): link inputs generated without the real libraries.** `tools/ios/probe/LinkInputs.*` reads the RxPlayer libraries' export tries from the base IPA and writes stub libraries (header, install name, build version, dependencies and the export trie copied byte for byte), a runtime stub and `libSystem.tbd`, choosing libraries as `convert_game.py` does. With the real base IPA and Dreaming Sarah's 35 objects it read 415 libraries and 100,868 exports in 3.4 s (31 MB peak) and chose the same 17 libraries in the same order. lld linked against the 748 KB of stubs gives a `Game.dylib` byte-identical to the link against the 30 MB of real libraries, and each stub's export listing matches its library's. `test_link_inputs.py` adds 13 tests, including a real lld link through a stub; `test-host.sh` passes with `clang++-18` and `g++`. `convert_game.py` now also counts re-exported symbols as exports and weak references as needed, as lld does; Dreaming Sarah's link is unchanged. At this dated step, the later in-process driver/device validation was still pending; the subsequent completed Phase C evidence supersedes that snapshot.
- **Phase C step 3 implemented and host-tested (December 16, 2026): compile, assemble and link in one process.** `tools/ios/toolchain/Toolchain.*` gives the converter's arguments to clang's driver and runs its jobs in-process (`-cc1` through a `CompilerInstance`, `-cc1as` through clang's `cc1as_main.cpp` built from the LLVM sources, `-disable-free` dropped), serves the rx headers from memory, compiles on threads with 16 MiB stacks, and links with lld's `lldMain`. Built on Linux with `build-host.sh` against the distribution's clang and LLVM 18.1.3 libraries and lld's Mach-O libraries built from `llvmorg-18.1.3`: `Module.cpp` and `Part0013.cpp` compile in-process to objects byte-identical to the command line, `Image.s` assembles to the same object as `clang`, and two links in one process (0.24 s together) give the same `Game.dylib` as `ld64.lld`. The whole of Dreaming Sarah then compiled, assembled and linked in one process on two threads in 70 minutes on a 2-core Linux machine (link 0.09 s); all 35 objects and the `Game.dylib` are byte-identical to the converter's. `test_toolchain.py` now has 9 tests. Known gaps are recorded in technical debt. The later Apple build and device acceptance are documented in the following dated entries; the old next-step wording is historical.
- **Phase C step 4 initial preparation state (December 16, 2026; later superseded by the accepted build below).** `3rdparty/llvm-project` is pinned to `llvmorg-18.1.3` with `update = none` (existing builds skip it; `submodule_status.py` accepts optional top-level submodules). `tools/ios/build-llvm-ios.sh` fetches that revision sparsely, builds the TableGen tools for the Mac and clang, lld and the AArch64 back end for iOS as static libraries, and installs a cacheable prefix with LLVM's license. With `RX_LLVM_IOS_PREFIX`, RxProbe links the toolchain and gains **5. Compile Challenge** (compile and link a random challenge in-process, then package it with **3. Package IPA**) and **6. Compile Part** (compile one generated part from Files and share the object and its SHA-256). `BuildChallenge` and `CompilePart` are host-tested (`test_toolchain.py`, 9 tests); the Objective-C++ changes have not been compiled. Workflows: Codemagic `rxprobe-toolchain-ipa` and GitHub Actions **RxProbe with on-device toolchain**. The user ran the Codemagic workflow.
- **Phase C step 4 Apple-built and artifact-verified (December 16, 2026).** Two Codemagic attempts stopped early and were fixed: the submodule pinned the `llvmorg-18.1.3` annotated tag object instead of its commit (`d8a1b77d`), and the iOS configure stopped at `c-index-test`'s install rule for bundle executables (`5a16ed4a` turns off `c-index-test`, `libclang` and bundle executables). The third run built `5a16ed4a` (Xcode 26.6 17F113, iPhoneOS SDK 26.5): the Mac TableGen tools, then all 2,232 iOS steps of clang, lld and the AArch64 back end, then RxProbe with the toolchain; the only link warning is the advisory duplicate `-lobjc`. IPA `aca663ca0d008de930827e3336e27677337b14724fae20907bea8169d279b275` (27,782,163 bytes, 10 members), ZIP `bad3998e70b2ed1714bf1f19d5ed55076e4fcc883ea1788a99c85aad4ef93449`, unsigned executable `e2c1a3d531c9cd2a6daef6bfd39729b8d5b23e76b54fd5fe053ad88b2cc7f6c6` (80,910,728 bytes, minimum iOS 18.0) with `LLVM-LICENSE.txt` in the bundle. The recovery archive verified and extracted, the IPA and ZIP recheck to the provider manifest (apart from the uploaded ZIP's name), and the executable holds both new buttons, the embedded rx headers and the toolchain, and links only system libraries. On the iPhone (iOS 27.3), **5. Compile Challenge** compiled and linked challenge 27150 in-process in 0.06 s (32,920 bytes, SHA-256 `1edfa60fef50b12c9ea236b1d71e463a55f64f45f8b98f18cb155711fdc48748`). **3. Package IPA** then refused this build's own IPA as a template: its 80.9 MB executable exceeds the packager's 64 MiB per-entry bound. The bound is now 128 MiB for later builds. With the earlier small RxProbe IPA as template, packaging wrote and verified the IPA and ZIP and then crashed building its export record, which read the hand-built image's layout that compiled records omit (`-[__NSPlaceholderDictionary initWithObjects:forKeys:count:]: attempt to insert nil object from objects[9]`); the record now adds those fields only when present. The phone's challenge library is byte-identical to the one `BuildChallenge` makes on Linux for 27150 (32,920 bytes, SHA-256 `1edfa60f…8748`), so the iPhone's in-process compile and link reproduced the verified Linux toolchain exactly; running the packaged challenge is not yet done.
- **Phase C step 5: a real Dreaming Sarah part compiled on the iPhone (December 17, 2026).** **6. Compile Part** compiled `Part0013.cpp` (4,227,456 bytes, SHA-256 `2cfd4e2e…a8d3`) with its `Module.hpp` in-process on the iPhone (iOS 27.3, A20 Pro) in 4.83 s, against 17 s on the 2-core Linux machine. The 633,624-byte object (SHA-256 `3d4c461668eed547f14e23df12ecf77c776cfffe43dba37ea30623a81232be9b`) is byte-identical to the Linux reference. Phase C was accepted on this evidence. At that time, running a packaged compiled challenge and the whole title on the phone remained open; the later challenge and Phase D evidence below supersedes that snapshot.
- **Phase D implemented and host-tested (December 17, 2026).** `tools/ios/convert/Convert.*` runs the whole PC conversion in one process: the new C++ SELF unwrapper (`SelfUnwrap.*`, a port of `unwrap_self.py` that passes the script's own suite through `test_self_unwrap.py`, 104 run and 11 skipped, 9 of them because they patch Python internals), `Relinker::Conversion`, `rx` translation and the guest image, then Phase B and C's compile, link inputs, link and packaging. On Linux with Dreaming Sarah's original `eboot.bin`, the unwrapped `eboot.elf` (also with the Python script, verbose report included), the relinked `app.elf`, the 34 translated files and the image files are byte-identical to the command-line relinker, `rx` and `rx_image` built from the same sources (7,539 functions, 706,931 instructions). The full Linux run then converted the title in one process in 3,955 s with two jobs (compile 3,950 s; every other stage under 3 s); the objects match `clang`, `Game.dylib` (`a8e37a32…34af`) matches `convert_game.py`'s link against the real libraries, and the IPA and ZIP match `game_package_host`, byte for byte. RxProbe with `RX_LLVM_IOS_PREFIX` now also builds the relinker library, Zydis and the converter (the CMake wiring builds on Linux) and gains **7. Convert Game** (up to three jobs); the toolchain workflows check out `3rdparty/zydis`. The Objective-C++ has not been compiled yet.
- **Phase D Apple-built and artifact-verified (December 17, 2026).** The first toolchain build at `ed99bd2d` stopped because the restored LLVM prefix made `build-llvm-ios.sh` exit before it fetched the LLVM sources that RxProbe compiles `cc1as_main.cpp` from; `062cb878` adds `tools/ios/fetch-llvm-source.sh` as its own workflow step. The user's Codemagic `rxprobe-toolchain-ipa` run at `062cb878` (Xcode 26.6 17F113, iPhoneOS SDK 26.5) then passed: IPA SHA-256 `baebb322ad0c8cfd500952334e28607b7c3e4e00e97e88913cb84c5168164e54` (28,794,868 bytes), ZIP `41c31a8d168fdf422aabbc5473c8f887b40d4e4b2e94840d9122eb756a1dbb43`, executable `3407302f9a4c0208aabfee370eba36b2a5ae5dba50bfa7fb4c73cf9d46a7c0a0` (83,501,784 bytes, arm64, minimum iOS 18.0, system dependencies only). An independent recheck matches the manifest and finds **7. Convert Game** in the executable. Three advisory warnings: two Zydis 64-to-32-bit conversions and duplicate libraries on the link line.
- **Phase D first physical run: all 35 files compiled on the iPhone, then the base IPA was gone (December 17, 2026).** On the iPhone (iOS 27.3, A20 Pro, LiveContainer), **7. Convert Game** with Dreaming Sarah's original folder and a Phase B game IPA as the base unwrapped, relinked and translated the title (7,539 functions, 706,931 instructions, the same as Linux) and compiled all 35 files with three jobs, without a memory or thermal stop. It then failed at the link inputs, the first stage that reads the base IPA: `input must be a regular file, not a symlink or special file: RecompileX-Game-6B40….ipa`. The document picker's copy of the base lives in a temporary folder that iOS may clear while the app runs, and the stage times were not logged. The work folder, also temporary, was intact, so only the picker's copy was removed. Fix: the converter now copies the base into its own work folder and checks it (`InspectBase`) before anything else, so a missing or wrong base fails in under a second; every stage logs its time; and input errors give the system's reason ("No such file or directory") instead of the regular-file message. On Linux, the late stages from a copied base, and from a game IPA used as the base, reproduce `Game.dylib` `a8e37a32…34af`, IPA `85a2c1df…7821` and ZIP `e08729aa…4c70`. A missing base now stops in 0.26 s. The immediate follow-up Apple build and successful offline conversion are recorded below; the contemporary “needs another run” note is historical.
- **Phase D fix Apple-built and artifact-verified (December 17, 2026).** The user's Codemagic `rxprobe-toolchain-ipa` run 6 built `80f7be6a` (Xcode 26.6, iPhoneOS SDK 26.5, cached LLVM prefix reused): IPA SHA-256 `2b659700d9f1b5708dcb43852ab2c1db60301af7422483f6eee748d610852d0e` (28,798,902 bytes), LiveContainer ZIP `30dd9279d9700094fa21da83a10f278d237f9e720e9973de3036a6aa7785097b` (28,712,799 bytes), executable `15327124dd47254538650181388c2ab190566518f3f99dee0a0d1df32dd9c461` (83,518,312 bytes, arm64, minimum iOS 18.0, unsigned, nine system dependencies). An independent recheck matches the manifest; both archives test clean; the executable contains the new base-copy and input errors and the stage-time message; the only warnings are the two advisory Zydis 64-to-32-bit conversions and duplicate libraries. At the time the next gate was a physical Phase D run; the subsequent successful conversion is recorded below.
- **Codemagic personal minutes exhausted (December 17, 2026).** After run 6, Codemagic reports that the personal account has no build minutes left and cannot start builds without billing. No further build is needed for the Phase D phone run. For later RxProbe or RxPlayer builds, `.github/workflows/rx-probe-toolchain.yml` runs on standard GitHub-hosted macOS runners, which are free for this public repository, but it has never run and its first run must build LLVM from scratch on a 3-core runner (300-minute job limit; the ccache is saved even if the job fails). The user's Mac mini, once it arrives, is the other option. Any build still needs the user's explicit authorization.
- **P0 physically accepted: Dreaming Sarah converted and played entirely on the iPhone (December 17, 2026).** With Codemagic run 6's RxProbe (`80f7be6a`), the iPhone (iOS 27.3, A20 Pro, LiveContainer) converted Dreaming Sarah's original folder offline, as the user reports, with a Phase B game IPA as the base. It started at 13:31:15 PST and finished in 1,625.9 s: base 0.04 s, unwrap 0.02 s, relink 0.11 s, translate 0.57 s, image 0.05 s, compile 1,622.9 s with three jobs (3,950 s with two jobs on the 2-core Linux host), link inputs 0.23 s, link 0.06 s, package 1.86 s. It translated 7,539 functions and 706,931 instructions (1 untranslated), compiled 35 files, and linked 497 needed symbols from 17 libraries. Outputs: `Game.dylib` `251af89ab5440916be73bf4ef0529670d21d5e9ca624d1aab6baa5d1924a51ee` (33,457,768 bytes), IPA `ce2703e614ccbec36c8abc098c503f8c83eec138ed6cc24ff0e71c17e711ba77` (65,634,583 bytes), ZIP `81c0393d8857c274f37ed611547e63eb20e3b2f8148d92e21541c57a3d9b5344`; the files the user shared match. The converted app launched at 14:03 PST and the user confirmed gameplay. `player.log` shows the A20 Pro Vulkan device and a three-image swapchain that followed the fold and rotation size changes, 48 kHz stereo audio with music and effects, a DualShock 4 driving jumps, swimming and the umbrella, save data mounted and loaded, and a return to the launcher layout. Compared with Linux, linking the Linux objects against this IPA's own base libraries reproduces `a8e37a32…34af`, so the base libraries do not change the output. The phone's `Game.dylib` has the same size, load commands, code and data, and differs only in `__unwind_info` (11,337 bytes) and the UUID derived from it: lld orders two compact-unwind entries at `_rx_lookup` differently under the iPhone's libc++ than under Linux's libstdc++ (see the debt fragment for on-device conversion). The known warnings recur: duplicate SDL Objective-C classes in two libraries, three shaders that need storage-image multisampling, and Metal's fixed primitive restart. Not validated: a full playthrough, saving across sessions, and other titles.
- **`setjmp` and `longjmp` translated (December 18, 2026); host-tested, not yet Apple-built.** For Mortal Kombat's next blocker, the recompiler now translates direct calls to `setjmp`, `_setjmp` and `sigsetjmp` and to `longjmp`, `_longjmp` and `siglongjmp` inline: the GOT slots come from the image's relocations by PS5 NID, `setjmp` fills the guest's FreeBSD-layout jump buffer and calls the host's `_setjmp` inside the recompiled function on a per-thread anchor, and `longjmp` restores the registers into the context and calls `_longjmp` to it (`rx/Jumps.hpp`, compiled into the title, so no library rebuild). New differential tests `rx_jump` and `rx_jump_split` pass 1,600 randomized runs each against the native code, and all 12 recompiler tests pass. Dreaming Sarah's translation has three such `setjmp` calls and one `longjmp`; the part holding them compiles with the phone's flags for arm64 iOS and needs only `_setjmp`, `_longjmp` and `__tlv_bootstrap` from libSystem. Because the shared rx headers changed, the next conversion of each game recompiles everything. Mortal Kombat needs converting again with the next RxProbe.
- **Phone test of the missing-import and unfolded fixes; Mortal Kombat reaches `setjmp` (December 18, 2026).** With build 10, Mortal Kombat converted again and now loads: its library opens, the guest starts, both Vulkan devices come up and a 2,034×1,398 swapchain is created, then the game stops at 14:35 PST with `std::runtime_error: setjmp_nid_postfix not implemented`, libc's `setjmp`, which reports `NotImplemented` off x86-64 because a non-local jump through recompiled code needs the recompiler to keep the frame that called it (already in debt and the recompiler's next steps). So the missing-import stubs work, and Mortal Kombat's next blocker is `setjmp`/`longjmp` support in the recompiler, after which it must be converted again. The unfolded fix did not work: hiding the player's window removed the starting text, but the screen stayed black with Dreaming Sarah running at 60 FPS behind it, and the user reports the library itself is black when RecompileX is opened unfolded. The diagnostics overlay, the one window created directly in a scene (`initWithWindowScene:`), stays visible, while the player's window and SDL's are created from the screen's bounds. The player now creates its window in the active window scene, moves its own, SDL's, the menu's and the overlay's windows into the active scene and to its bounds when a scene connects, activates or enters the foreground and when SDL's window appears, and logs the screen, every scene (state, bounds, orientation) and every window (frame, scene, hidden, key) at each of those moments, so the next unfolded log shows the geometry either way. Not yet Apple-built.
- **Conversions resume and reuse compiled files (December 18, 2026); host-tested, not yet Apple-built.** RxProbe keeps each title's compiled objects in `Documents/ConvertCache/<title ID>`, keyed by the generated source, arguments, headers and LLVM version, and saves each as soon as it compiles; the next conversion copies matching objects. A cancelled or failed conversion resumes, and a change that leaves the generated code alone recompiles nothing. A successful conversion deletes that title's unused objects; `convert.json` reports `reusedObjects`.
- **Games added and removed as files implemented and host-tested (December 18, 2026); not yet Apple-built.** At the user's request the split is: inside LiveContainer, games are added as files; outside it, the IPA route stays primary. LiveContainer's source (`LiveContainer/LiveContainer` at `8db9124`) shows that opening an app from its list runs `signApp`, which signs every unsigned top-level `.dylib` in the app's tweak folder and the global Tweaks folder, including names ending in `.disabled`, which TweakLoader skips; LiveContainer gives guests that folder as `LC_GLOBAL_TWEAKS_FOLDER`. An installed app is re-signed only when its main executable's signature is invalid, so a file placed inside RecompileX needs **Force Sign**, the fallback. After a conversion inside LiveContainer, RxProbe now also writes the game library to that folder as `RecompileX-Game-<title ID>.dylib.disabled` with `RecompileX-Game-<title ID>.json` (`InstallGameFile`: checked like a packaged library, copied, hash-verified, renamed into place; 3 new host tests), and says to reopen RecompileX from LiveContainer's list instead of importing. The player lists those games before packaged ones and, if one fails to load, says how to get it signed. Swiping a game removes it: file games and, inside LiveContainer, packaged games are deleted; where the bundle is read-only it is hidden by name, size and date. *Remove game and its files* also deletes its data folder and `Documents/RecompileX/<title ID>`. Game libraries now also carry `@executable_path/Frameworks` as a run path (on-device and PC converters), so one loaded from the Tweaks folder finds the player's libraries. RxProbe also gains **8. Update RecompileX** (`UpdatePlayer`): it rewrites a chosen RecompileX IPA with only the embedded player and library marker replaced, verifying every member, so player changes no longer need a conversion (3 new host tests). Converting again is only needed when the game's own code changes: the translator, the generated code's ABI with the libraries, or how it is linked. Needs one RxProbe build and an IPA import to update the player, then a phone test.
- **Missing-import and unfolded fixes Apple-built and artifact-verified (December 18, 2026).** Codemagic build 10 of `1a65fd93` (Xcode 26.6 build 17F113, iOS SDK 26.5; build 9 failed while cloning submodules when github.com became unreachable) produced `RxProbe-unsigned.ipa` `53b9a634…6dd8369` (28,866,107 bytes) and the LiveContainer ZIP `9af9d929…e7120f2`, both matching the manifest. RxProbe `e6e6571d…ccaa9d4` contains the missing-import stubs and their `convert.json` field; `PlayerUpdate.zip` (`b60463ed…63511d1`) holds RxPlayer `d7aaf15f…e0c772d` (148,544 bytes), which hides the starting window when SDL's window appears. Not yet run on the phone: next is reconverting Mortal Kombat onto the current two-game RecompileX IPA and launching both games unfolded.
- **Mortal Kombat load failure and unfolded black screen fixed in source (December 18, 2026); not yet Apple-built.** Mortal Kombat: Legacy Kollection showed "Cannot load the game library … Symbol not found: _otIKRcJlh1A … Expected in: /usr/lib/libSystem.B.dylib": a PS5 function NID that no RecompileX library exports. Link planning put every leftover symbol in `libSystem.tbd`, and dyld binds every import at load, so one unknown NID stopped the whole library from loading. On the phone the converter now checks each leftover against the running libSystem with `dlsym`; the ones it lacks become `MissingImports.s` stubs that stop the game through `NotImplemented_nid_no_patch` with the NID if called (3 new host tests; the stubs assemble and link with clang/ld64.lld 18). The unfolded black screen is a window-order problem, not a size problem: the user's 11:02 PST `player.log` from an unfolded launch shows the swapchain created at 2,034×1,398 (the unfolded display) and Dreaming Sarah booting normally, while the screen showed the player's "Starting Dreaming Sarah" window at 60 FPS in the overlay, so the game was presenting underneath it. The player now hides its own window when SDL's game window becomes visible. Both changes reach the phone with the next RxProbe: reconverting Mortal Kombat onto the current RecompileX IPA relinks its library and updates the player. The PC route still binds unknown NIDs to libSystem (debt).
- **P1 game library physically working; second title converted on the iPhone (December 18, 2026).** With build 8, the iPhone converted Mortal Kombat: Legacy Kollection (PPSA28068) onto the P0 game IPA in 4,408 s (compile 4,402.6 s with 3 jobs; 33,499 functions, 1,806,869 instructions, 20 untranslated, 35 files, 929 needed symbols from 30 libraries): `Image.s` assembled this time, confirming the per-piece image fix. Game library `b906a00a…065d8` (72,469,552 bytes), IPA `894f6e2b…f8a84`, ZIP `fcb76afd…ff1c6`; the log reports "player library (player updated): PPSA28068". After import, RecompileX opened on the branded library at 10:42 PST showing Dreaming Sarah (the kept legacy `Game.dylib` with `Documents/app0`) and Mortal Kombat (`Game-PPSA28068.dylib`, its folder found by title ID), both Ready, with the diagnostics setting. At 10:49–10:50 PST the user confirmed in Dreaming Sarah that the three-finger tap opens the RecompileX menu (Hide diagnostics, Quit to library, Resume) and that the overlay works: 58–60 FPS, CPU 54–60%, 696 MB used with 7,496 MB free, heat Normal then Warm, battery 15%. Not yet reported: Mortal Kombat gameplay. The website shows the library screenshot (`website/assets/recompilex-game-library.webp`, status bar and LiveContainer's side tab removed) and marks the library done; the README and the iPhone guide describe it.
- **P1 RxProbe Apple-built and artifact-verified (December 18, 2026).** Codemagic run 8 of `rxprobe-toolchain-ipa` at `88414ca5` (Xcode 26.6 17F113, iPhoneOS SDK 26.5) passed: IPA `f829b36b…541019` (28,858,602 bytes), LiveContainer ZIP `721e3ba0…6c1845`, executable `af8d92a8…e3a402` (83,564,432 bytes), unsigned, arm64, iOS 18.0. `PlayerUpdate.zip` (`411fbe65…fd57a3e`) holds `RxPlayer` `d3ee2940…6cf8920` (148,544 bytes, unsigned `MH_EXECUTE`, SDK 26.5, UIKit, Foundation, CoreGraphics, QuartzCore) and the marker. An independent `verify_artifacts.py` run reproduces the manifest, the executable carries the new step 2 and library messages, and the player carries the library, menu and diagnostics strings. On Linux, packaging Dreaming Sarah with this `PlayerUpdate.zip` onto the published preview player gave `Frameworks/Game-PPSA02929.dylib` (`a8e37a32…34af`), `RxGame-PPSA02929.json`, the new executable and the marker, and kept the base's `Info.plist`, 15 icons and every other member. Next: the phone test of the library, the quit and the overlay, and a second conversion of PPSA28068 to check the `Image.s` fix.
- **Codemagic RxProbe toolchain build at `e9b12c55` (December 18, 2026).** The user turned on Codemagic billing for this build. Xcode built everything and the post-build step now resolved its paths, then failed copying `core/recompiler/player/RecompileXLibrary.json`: the root `.gitignore` ignores `*.json`, so the library marker had never been committed (local builds and tests had the untracked file). It is now committed with an exception in `.gitignore`; `git status --ignored` shows no other ignored file among the new sources.
- **Third GitHub-hosted RxProbe toolchain run (December 18, 2026).** At `ac2b8915` on `macos-15`: LLVM for iOS built in 40 minutes and both caches were saved this time, the portable host tests passed with `SDKROOT`, and Xcode compiled and linked everything, `Player.mm` and the new `GuestImage.cpp` included, without warnings in the new code. The RxProbe post-build step then failed copying `build-rx-probe/Release${EFFECTIVE_PLATFORM_NAME}/RxPlayer.app/RxPlayer`: under Xcode, `$<TARGET_FILE>` and `$<TARGET_BUNDLE_DIR>` leave `${EFFECTIVE_PLATFORM_NAME}` for the script's shell to expand, and `VERBATIM` escaped it. The step no longer uses `VERBATIM`; its paths have no spaces, and a Ninja rehearsal still produces `PlayerUpdate.zip`. The next run should restore LLVM from the cache.
- **Second GitHub-hosted RxProbe toolchain run (December 17, 2026).** Run at `049d5d8a` on `macos-15-arm64` with Xcode 16.4 (16F6), iPhoneOS SDK 18.5, Apple clang 17.0.0 and CMake 4.5.1: LLVM, clang and lld for iOS built from scratch in 41 minutes (83 archives), then `build-rx-probe.sh` stopped at its first portable C++ test with `'cstdint' file not found`, because Xcode's `clang++` called by its full path has no macOS SDK unless `SDKROOT` names one. `test-host.sh` now sets `SDKROOT` from `xcrun --sdk macosx` on macOS. Both cache saves were refused (`Relative pathing '.' and '..' is not allowed`), so the LLVM build was not kept; the workflow now resolves the paths beside the checkout to absolute ones in a first step.
- **First GitHub-hosted RxProbe toolchain run fixed before its build (December 17, 2026).** Run 50238870091 of `rx-probe-toolchain.yml` at `19e1d21a` got a `macos-15-arm64` runner (image 20261215.0602) and failed after 4 s in "Select Xcode and verify host and target architectures" with no message: `prepare-hosted-runner.sh` asks `brew list --versions ninja ccache pkg-config`, which exits 1 when one is missing, and the workflow installed its tools only after that step (`rx-probe.yml` never did). Both workflows now install `ninja`, `ccache` and `pkg-config` first, as `ios-libs.yml` does, and the script says which tools are missing. Checked with stand-in commands for both outcomes, `bash -n`, YAML parsing, `preflight.py` and `test_preflight.py`.
- **Guest image assembled without remapping the whole image per piece (December 17, 2026).** The user's first other title, Mortal Kombat Legacy Kollection (PPSA28068, 33,499 functions, 1,806,869 instructions), was converted on the iPhone with the preview RxProbe: unwrap, relink (958 NID references), translate and image passed, and `Image.s` failed to assemble while the C++ parts compiled; the assembler's message was not yet captured. LLVM 18's `SourceMgr::OpenIncludeFile` opens and maps the whole file for every `.incbin` and keeps every mapping until the end (traced on Linux: 849 `mmap`s of Dreaming Sarah's 10.9 MB `Image.bin`, 9.2 GB of address space), and a failed map is reported as a missing incbin file, so the cost grows with the image size times its pieces. `WriteGuestImage` now writes `.zero` for zero runs of at least 16 KiB, `.byte` for pieces of at most 256 bytes and one `Image.<n>.bin` per larger piece, so each byte is mapped once: Dreaming Sarah's image becomes 86 files of 9.7 MB in total, `Image_s.o` is byte-identical to before, and the 10 differential tests pass. The fix needs an RxProbe build to reach the phone; whether it is the only cause of the PPSA28068 failure waits on its message.
- **First GitHub Release published (December 17, 2026, 17:33 PST).** The user published the pre-release [`recompilex-preview-2026-12-17`](https://github.com/icbto09/RecompileX/releases/tag/recompilex-preview-2026-12-17) by hand; this session cannot create releases or push tags. Its tag is on `3efc19e5`, and its notes name the build commits. Assets, with the digests GitHub reports: `RxProbe-unsigned.ipa` `2b659700…852d0e` (Codemagic run 6 of `80f7be6a`, matching its manifest), `RxProbe-unsigned-manifest.json` `a38063d9…f4ac9c`, `RxPlayer-unsigned.ipa` `c300178b…0f991c8` and `SHA256SUMS.txt` `6cc0181a…bcfc2`. The player is the one used for the P0 run: the base of that run's game IPA with only `Frameworks/Game.dylib` removed, every other member byte-identical, all 414 libraries matching its `RecompileXBuildManifest.json` (Codemagic libraries build of `abb1ee92`, with `libSceAgcDriver.prx` from `e7c4084f` and `libc.prx` from `e98ae051`), and an unsigned `MH_EXECUTE`; packaging Dreaming Sarah against it on Linux gave the known `Game.dylib` `a8e37a32…34af`. The release makes one app per game; the library player needs the next RxProbe build. The libraries package for PC conversion is not published. Publishing started only the Pages run for the `release` event, which skipped as its condition requires. The guides, the README and the website's iPhone card now link the Releases page; the website shows it after the next Pages deploy.
- **P1 game library, quit to library and diagnostics implemented and host-tested (December 17, 2026).** Requested by the user after P0; on-screen controls are deferred at the user's request. `core/recompiler/player/Player.mm` now opens on a RecompileX-branded game library (titles and icons from each game's `sce_sys`, a Settings switch for diagnostics), finds each game's data folder in Documents by title ID without renaming, gives each game its own root (`Documents/RecompileX/<title ID>` with an `app0` link, or `Documents` for an existing `Documents/app0`, which keeps Dreaming Sarah's saves), and adds a three-finger in-game menu with *Show/Hide diagnostics*, *Quit to library* (sync written files, end the process; reopen for the library) and *Resume*. The overlay shows frames per second from Metal drawables, process CPU, memory footprint and available memory, thermal state and battery; iOS has no battery-temperature API. `GamePackage` and `Convert` add the library layout (`Frameworks/Game-<title ID>.dylib`, `RxGame-<title ID>.json`, `RecompileXLibrary.json`), keep every other base member, and accept the new player from RxProbe's embedded `PlayerUpdate.zip`, a ZIP so that LiveContainer cannot sign the player inside RxProbe; the base's `Info.plist` and libraries are kept, so one RxProbe build updates the player without a libraries build. `convert_game.py` gains the same layout and `--player`. Checks: `test_game_package.py` 27 tests (6 new, with sealed-update, unexpected-entry, link and signed cases), `test_verify_artifacts.py` 12 (2 new, `PlayerUpdate.zip` validation), new `tools/ios/tests/test_convert_game_package.py`, `preflight.py` and `test_preflight.py`, strict `-Wall -Wextra -Wshorten-64-to-32 -Werror` builds, and Objective-C++ syntax checks of `Player.mm` and RxProbe's convert flow against stub headers. On Linux with the real 422-member base, the update path gave `Game-PPSA02929.dylib` byte-identical to the legacy link (`a8e37a32…34af`) and kept every base member, converting again onto that output reproduced the same IPA, and the legacy path still gives IPA `85a2c1df…7821` and ZIP `e08729aa…4c70`. The `RxPlayerUpdate` target and the post-build archive step are not yet Apple-built. Next: one RxProbe toolchain build, with the user's explicit authorization, then a phone test of the library, quit and overlay. Known gaps are in the technical debt (fragment `feat-ios-player-library.md`).
- **Mandatory remote-build conservation gate.** The user reports the free Codemagic macOS allowance is now 250 minutes/month, down from 500. `AGENTS.md`, this task file and `IOS.md` now require complete local tests, strict warnings, platform API/framework/link audit, downstream packaging review, generated-configuration checks where available, open risks, smallest-target justification, independent review and explicit user authorization before any remote run. Do not spend provider minutes to discover issues that can be caught locally.
- Keep GitHub as the source and management platform; preserve manual GitHub-hosted macOS runner choices and security improvements. Codemagic remains the active manual provider. Bitrise is a promising long-term option after support confirmed ephemeral single-job VMs, repository scope and Xcode 26.6; its shared cache has no GitHub branch scoping. Do not integrate or activate it without separate instructions. WarpBuild is discontinued for personal GitHub accounts.
- Keep this document current for Codex and the Game Troubleshooting and Development ChatGPT project. Keep raw logs and investigation notes out of the repository.

### RxProbe build reliability audit

**Paid-build preflight and cost review.** The newest reported Codemagic failure
was the test expectation described above; the extractor's missing-parent
diagnostic was correct and may report alias resolution either way on Darwin.
The integrated `rxprobe-toolchain-ipa` workflow now runs the standalone
preflight immediately after installing the small build utilities, before
Zydis checkout or LLVM work. The gate runs portable regressions, strict
conversion warnings, the 62-case PKG ASan/UBSan suite, deterministic fixture
coverage and (on macOS) a fresh CMake iOS project plus target-scoped Release
settings for RxProbe and RxReference. Its revision stamp requires a clean tree
and exact `HEAD`; the later build skips only the duplicate host suite. The
full prefix-enabled project still gets its own settings audit, build,
post-link checks and artifact verification.

The `fetch-llvm-source.sh` step is retained because the app build compiles
`cc1as_main.cpp` from the pinned source checkout even when the LLVM library
prefix is restored from cache; the prefix itself does not include that source.
It performs no compilation, and the preflight now runs before it. LLVM prefix
reuse remains keyed by source revision, builder-script hash, Xcode version and
deployment target. The host stamp removes only the duplicate regression run
after LLVM. Related portable failures now stop before source retrieval and the
expensive compile stage. This is a cost reduction, not a remote-build
recommendation.

Cross-platform review found no evidence justifying weaker path or archive
checks. The tests now do not assume Linux's temporary path shape; path
collision tests exercise both case-sensitive and case-folded semantics; ZIP
permissions and inventory are explicit; shell scripts are syntax-checked one
at a time; and package publication remains no-replace with platform-specific
atomic calls. The root-to-leaf output walk continues `O_NOFOLLOW` and opens
each directory descriptor; whether all iOS/LiveContainer sandbox ancestors
permit those opens is not confirmed. No iOS `O_SEARCH`/alternate traversal
change is justified without Apple SDK/device evidence. `/tmp` or `/var`
aliasing remains a plausible, not proven, explanation for the old physical
generic error.

The current Linux environment has GCC and Python but no `clang++`, CMake,
`xcodebuild`, Apple SDK or iOS simulator. Host tests and source checks can run
here; Xcode target-setting queries and AppleClang sanitizer coverage cannot.
`docs/dev/IOS.md` contains a copy-ready Linux preflight command and a local
Mac mini procedure that reuses the validated prefix and host stamp while
producing a fresh application build directory. No provider build, dispatch,
game-file transfer or remote packaging was performed.

The last user-authorized Codemagic log reached the final app link after
Objective-C++ compilation and `RxReference` linking. The link failed for
`_CGRectGetMidX` and `_CGRectGetMidY` because CoreGraphics was absent from the
link dependencies. The published CMake target now links CoreGraphics. The
same log reported duplicate `-lobjc`; the prior runtime linkage succeeded,
so Xcode's default Objective-C runtime linkage is preserved. That warning is
advisory if the linker succeeds; link failures and nonzero build status remain
fatal. No provider retry was started.

The target-scoped precompile audit reads `xcodebuild -showBuildSettings` for
RxProbe and RxReference Release. Required system frameworks can appear in
`OTHER_LDFLAGS` or as references in RxProbe's generated Xcode Frameworks build
phase. Confirmed absence in both is fatal. If the generated Apple project
representation cannot be parsed, preflight prints the affected link inputs as
uncertain, and the post-link Mach-O verifier remains strict. Deployment target
versions such as `18.0` and `18.0.0` are normalized. An unset
`CLANG_LINK_OBJC_RUNTIME` is treated as Xcode's default with an advisory;
explicitly disabling it remains an error. RxReference's install name,
architecture, SDK, deployment target, signing state and runtime search path
remain required.

A fresh build now explicitly creates its build directory before CMake opens
`rxprobe-cmake-configure.log`. A shell regression runs that helper against a
nonexistent nested directory and checks that the log can be opened afterward.
The portable suite also checks framework-phase linking and the exact prior
link diagnostics.

After a successful app compile, `app_provenance.py` records the clean source
revision, Xcode/SDK versions, file hashes and sizes, executable modes and app
directory layout. `recovery_archive.py` writes a dedicated
`RxProbe-compiled-recovery-not-installable.tar.gz` containing `RxProbe.app/` and
`rxprobe-app-provenance.json`. Its bounded extractor rejects traversal,
symlinks, special files, duplicate paths, excessive size and privileged
permission bits, then verifies the extracted app against its provenance.
GitHub and Codemagic collect this archive separately from validated IPA/ZIP/
manifest outputs; failure diagnostics also retain it when app compilation
completed. The recovery archive is not an installable deliverable. The
package-only helper can use it to revalidate and package without recompiling.

**Independent review of `d75e2d51` (December 16, 2026).** `tools/ios/probe/test-host.sh`,
which `build-rx-probe.sh` runs before configuring, failed one of its 36 tests on
Linux: `test_rejects_tampered_ipa_and_unsigned_signature_files` rewrote the
fixture IPA with bare member names, so Python gave every member mode `0600`, and
the verifier reported a permission mismatch on whichever member the filesystem
listed first. The test passed only where `RxProbe` was listed before
`Info.plist`, so the outcome depended on directory order and could have stopped
the provider build before compiling. The test now keeps each member's
`ZipInfo`, so the tampered executable is the only difference, and asserts the
permission mismatch separately. The verifier was correct and is unchanged. The
full portable suite (36 Python tests, strict syntax checks, native archive and
probe fixtures) passes with `g++` on Linux; Apple compilation, linking and
packaging remain unverified until the authorized build.

**First authorized build of `1d2165d6` (Codemagic, December 16, 2026).** The
portable suite passed all 36 Python tests with Xcode 26.6's `clang++`, then the
strict syntax check of `IpaArchive.cpp` stopped the build before configuring:
`-Wimplicit-int-conversion` (part of clang's `-Wconversion`, not GCC's) rejected
`std::uint16_t(a) | std::uint16_t(b) << 8`, which promotes to `int`. No app was
compiled, so there is nothing to recover. `U16` now converts the combined value
explicitly. The portable suite passes with both `clang++-18` and `g++` on Linux;
run it with `RXPROBE_HOST_CXX=clang++-18` before recommending another provider
build, because GCC does not report this class of warning.

**Second authorized build of `ccd07f0d` (Codemagic run 9, December 16, 2026):
succeeded; artifacts independently verified; Phase A had not yet been physically
run at that point (superseded by the later acceptance recorded below).**
Xcode 26.6 (17F113), iPhoneOS SDK 26.5, arm64, deployment target 18.0; the
only linker diagnostic was the known advisory duplicate `-lobjc`. Downloaded
artifacts and their SHA-256:

| Artifact | SHA-256 |
| --- | --- |
| `RxProbe-unsigned.ipa` (79,931 bytes, 9 members) | `a17281a4f2cd4af4078600b6bdae9ff9613f1643d99a9517d57d82ef480c1636` |
| `RxProbe-unsigned.zip` (LiveContainer ZIP, 78,568 bytes) | `8f1c885bc821933471dddd27d6d061a889da6b015571612113152f8e7e63a044` |
| `RxProbe` executable (MH_EXECUTE, 233,168 bytes, unsigned) | `9be979d543a95634e44518089007c96c15fe9a432b92ed97cd158b78c5307696` |
| `RxReference` framework (MH_DYLIB, 32,904 bytes, unsigned) | `12c7d5351c1eb222456b603314bfd3650ba6571f7e83b169ccc4c4902a51e1e8` |

On Linux, `recovery_archive.py --verify` and `--extract` accepted
`RxProbe-compiled-recovery-not-installable.tar.gz` for source `ccd07f0d`;
`verify_artifacts.py` rechecked the downloaded IPA and ZIP against the
recovered app and produced a manifest identical to the provider's
`RxProbe-unsigned-manifest.json`; the separately downloaded `RxProbe.app`
contents match the recovered app byte for byte. The app is iPhoneOS arm64,
minimum iOS 18.0, bundle `com.recompilex.RxProbe`, with no code signature or
provisioning profile. At that point the next gate was physical Phase A
acceptance through LiveContainer (bundled reference returns 42; two fresh
on-device challenges packaged, imported and returning their recorded values).
The later successful acceptance below supersedes this historical gate.

**First physical Phase A attempt with run 9 (December 16, 2026, iPhone Duo,
iOS 27.3, LiveContainer): packaging passed; the native return was never
measured.**

The user confirms Airplane Mode was on for the whole attempt.

- The bundled `RxReference` returned 42 (`PASS`) on every launch.
- Loading a freshly generated ad hoc dylib directly was refused by iOS (`code
  signature invalid`, errno 1), as before. This is expected and is not the
  acceptance path.
- Challenges 52345 and 56837 were generated, embedded in the user's unsigned
  run 9 template, and exported as IPA and LiveContainer ZIP. The exported files
  were checked independently on Linux. Their SHA-256 values match the on-device
  export records (IPAs `6865f0bc…f2d4` and `79fffe11…4056`, ZIPs
  `18dc6e96…8899` and `e6c03274…e66b`). Each ZIP holds exactly its IPA. Each
  packaged `RxProbe` executable is byte-identical to run 9's
  (`9be979d5…7696`). Each `RxProbeChallenge.dylib` matches its recorded hash
  and disassembles to `mov w0, #N; ret` for its challenge. The two packages
  have distinct bundle identifiers.
- Both packages installed through LiveContainer and launched. LiveContainer
  re-signed each challenge dylib (the installed hashes differ from the
  originals). RxProbe's signature inspector does not parse LiveContainer's
  signature ("Unsupported CodeDirectory or hash scheme"). For packaged
  challenges, `loadProbe` returned at that point, so `dlopen`, `dlsym` and the
  native call never ran. The bundled reference continues past the same
  inspection failure, which is why it still passed.

Phase A is therefore neither accepted nor refuted. `Main.mm` now stops after a
failed inspection only for an unpackaged generated image. A packaged challenge
reports the inspection result and goes on to `dlopen`, so the native return
value decides the result. This needs a new authorized RxProbe build. The
physical retest must use that build's IPA as the template, because packaging
copies the template's executable, which still has the early return in run 9.

**Third authorized build of `cbbd3bc0` (Codemagic run 10, December 16, 2026):
succeeded; artifacts independently verified.** The toolchain matches run 9.
The only linker diagnostic is the advisory duplicate `-lobjc`. The recovery
archive verified and extracted for `cbbd3bc0`. The IPA and ZIP rechecked
against the recovered app give the provider's manifest exactly, apart from
the uploaded ZIP's file name. The downloaded `.app` matches the recovered app.
Run 10's IPA is the template for the Phase A retest.

| Artifact | SHA-256 |
| --- | --- |
| `RxProbe-unsigned.ipa` (79,930 bytes) | `8e588a0ef43b4d0d35ea2a5082eacc82ba3e57ea0f0f2478048c0e50e248465e` |
| `RxProbe-unsigned.zip` (78,579 bytes) | `4916cc9f632d3f7a5d517679a80012129a1e01c670b3343ceef5e08d60dc241b` |
| `RxProbe` executable (unsigned) | `f52dd99e37e2645fc6759ff1f9ed33074ff35635a9cacadddee087489a0f0a43` |

**First native return of on-device generated code (December 16, 2026, iPhone
Duo, iOS 27.3, LiveContainer, run 10 template).** The bundled reference
returned 42. Challenge 1239 was generated on the phone and packaged from the
run 10 template into an IPA (`11bd9e12…a013`) and a ZIP (`b88844d3…2eed`). The
packaged app was imported through LiveContainer and launched. LiveContainer
re-signed the challenge dylib (original `9a254f3b…e957`, installed
`7835cba6…4de6`). The app then reported `Native dlopen`, `Loaded. Looking up
rx_probe`, `Calling rx_probe, expected 1239` and `PASS — returned 1239`. On
Linux, the exported IPA and ZIP match the on-device record, the packaged
executable is run 10's (`f52dd99e…0a43`), and the challenge dylib is
`mov w0, #0x4d7; ret`. Phase A acceptance requires a second, different
challenge to pass the same way; that run is pending.

**Phase A passed for a second challenge (December 16, 2026).** A second, different
challenge, 13777, was generated, packaged from the same run 10 template
(IPA `f62e520f…65af`, ZIP `0aa21045…39f9`), imported and re-signed through
LiveContainer (original dylib `e97626b2…2b42`, installed `40c81937…775e`), and
the installed app reported `Calling rx_probe, expected 13777` and `PASS —
returned 13777`. On Linux, the exported IPA and ZIP match the on-device record,
the packaged executable is run 10's (`f52dd99e…0a43`), the challenge dylib is
`mov w0, #0x35d1; ret` and differs from challenge 1239's, and both packages
have distinct bundle identifiers. Two fresh random challenges thus produced
native ARM64 Mach-O images on the phone that were exported as unsigned IPAs,
signed and installed by LiveContainer, loaded with `dlopen` and returned their
recorded values with no computer or provider in the loop. The user reports Airplane Mode was off for challenge 1239 and on for challenge 13777. A third challenge, 33277, then ran entirely in Airplane Mode (user-confirmed) with the run 10 build: the installed app reported `PASS — returned 33277`; on Linux its IPA (`b67cc331…de9f`) and ZIP (`4008e9ea…f43a`) match the on-device record, the packaged executable is run 10's and the challenge dylib (`a5f483cd…41ab`, re-signed to `475f31e3…2d72`) is `mov w0, #0x81fd; ret`. With 13777 and 33277 as two distinct offline challenges, Phase A is accepted. The bundled
reference returned 42 in every session. Direct `dlopen` of an uninstalled ad
hoc image is still refused by iOS (`code signature invalid`, errno 1), so
generated code must go through LiveContainer packaging. RxProbe's signature
inspector cannot read LiveContainer's re-signed images; this is diagnostic
only. Phase A does not cover game-sized packaging (Phase B), compilation and
linking on the phone (Phase C) or Dreaming Sarah (Phase D).

The final host entry-point run passed: 3 fresh-directory tests, 14 preflight
tests, 10 artifact-verifier tests, 3 app-provenance tests, 4 recovery-archive
tests and 2 package-helper tests, plus native archive/challenge fixtures and
strict integer-conversion checks. Coverage includes generated-project link
representations, runtime/deployment normalization, archive create/verify/
extract, executable modes, source provenance, changed-byte rejection,
unsafe-member rejection and packaging an extracted app without recompilation.
This workspace has no AppleClang, CMake,
Xcode or iPhoneOS SDK. Actual generated Xcode output, Apple `ditto` behavior,
provider artifact layout, iOS compilation/linking and LiveContainer execution
remain unverified.

The next integrated platform check must be the manual Codemagic
**`rxprobe-toolchain-ipa`** target, capped at 120 minutes. The user specifically
requires this full app so PKG inspection extends the accepted converter,
player-update path and on-device LLVM/Clang/LLD toolchain. The 30-minute
`rxprobe-unsigned-ipa` target omits accepted integration and is not suitable
for subsequent integrated development. Independent review and the user's
manual dispatch are still required; no build was authorized or started here.
The user's 250-minute monthly Codemagic allowance is conserved. No game files,
private logs or credentials may enter provider artifacts.

### First gameplay and official branding milestone

The user confirms that physical iPhone Duo testing on December 15, 2026,
reached interactive Dreaming Sarah gameplay through LiveContainer with graphics,
music, sound effects and GameSir G8+ controller input. The supplied gameplay
scene and menu screenshots are the public compatibility evidence. This is the
first gameplay milestone, not a complete playthrough, save/load validation or
general compatibility claim. An unfolded-launch black screen with audio,
first worked around by launching closed in landscape, was fixed in the December
18 preview (user-confirmed). Prior first-frame/Vulkan validation and the portrait upper-left
rendering observation remain recorded separately.

The supplied `RecompileX-branding.zip` is the artwork source. Its README is the
root landing page, with the requested repository description and the tagline
“Recompile locally. Play natively.” The original AnyPS5 README and 17
translated pages are retained under `docs/upstream/`; their relative links now
resolve there and are not linked as RecompileX translations. The original
GPL-2.0-only license, upstream copyright attribution and third-party notices
remain intact. The README includes only user-supplied logo and gameplay images;
no game binary, firmware, key or private device log is present.

The official 1024px icon master is preserved at
`docs/assets/branding/AppIcon-1024.png`. Fifteen PNG derivatives are in
`core/recompiler/player/AppIcons/`; CMake copies them into the iOS app bundle,
and `Info.plist` sets the RecompileX display name and standard iPhone/iPad icon
metadata while retaining the `RxPlayer` executable and bundle identifier. The
metadata places 60-point and 76-point icons first, matching LiveContainer's
current `LCUtils.m` packaging behavior at commit
`5c4900e1f20d802c043646f55c93c66dcd131db0`.

`tools/ios/brand-unsigned-ipa.py` provides local branding for an existing
unsigned IPA. It refuses signed/provisioned bundles and Mach-O code signatures,
does not overwrite input or output files, updates only Info.plist, adds icons,
checks ZIP integrity and verifies every existing non-icon member hash. It then
calls `package-unsigned-ipa.sh` to produce the LiveContainer ZIP. Synthetic
end-to-end tests used a 414-PRX fixture and confirmed unchanged PRX, Game.dylib,
runtime, manifest, game-resource and entitlement hashes; the conversion and
targeted replacement fixtures also confirm branding survives repackaging.
The user has since confirmed that the official RecompileX icon and application
display name are physically visible in LiveContainer. The branding milestone
is validated on device.

The 1280x640 GitHub social preview is prepared at
`docs/assets/branding/social-preview.png`. Repository README links and relative
image paths pass `tools/tests/test_recompilex_branding_links.py`. The GitHub
connector confirms repository admin permission but exposes no repository
description/topics/social-preview mutation method; `gh auth status` reports
that the configured `GH_TOKEN` is invalid. Therefore the exact remote About,
topics and Social preview settings could not be updated in this session; the
copy-ready description is in the README and the preview asset is prepared for
the repository settings page.

Local regression commands passed for
`tools/ios/tests/test_brand_unsigned_ipa.py`,
`tools/ios/tests/test_replace_ios_library_in_ipa.py`,
`tools/ios/tests/test_manifest_generation.py`,
`tools/ios/tests/test_macho_inspect.py`,
`tools/ios/tests/test_submodule_status.py` and
`tools/tests/test_recompilex_branding_links.py`. No native iOS build, remote
build or game-file upload was performed.

### Official project website and Pages integration

The static site under `website/` targets
`https://icbto09.github.io/RecompileX/`. It uses the provided RX branding,
Dreaming Sarah screenshots, and a locally hosted social preview. Semantic
HTML, responsive CSS and system fonts provide a near-black silver/red layout
without JavaScript, remote fonts, analytics, tracking pixels or external asset
requests. The compatibility section says interactive gameplay was verified in
tested scenes and clearly leaves full playthrough and save/load persistence
unvalidated. The architecture distinguishes today's computer-based
conversion from the planned fully offline, on-device extraction,
recompilation, linking and unsigned IPA export. AnyPS5 authors and upstream
tools are attributed, and upstream compatibility statistics are not presented
as RecompileX results.

The `.github/workflows/pages.yml` artifact combines `website/` with the
existing WebAssembly converter under `/converter/`, matching release libraries,
progress, history, badges and `input-mapper/`. The converter keeps its relative
module and WASM layout; its progress/history links are adjusted for the new
route. Run #5, manually authorized at `d89ac6542116ef8f122782f43007cd1524a67039`,
was skipped before starting either job. GitHub confirms `icbto09/RecompileX`
remains a fork of `boykopovar/AnyPS5`; the inherited `!fork` job condition was
the root cause. The workflow now runs for RecompileX only on
`workflow_dispatch` with `deploy_recompilex_website=true`. Push, schedule,
release and Release-completion events skip its Pages job before runner
allocation. The assembly step has the same explicit manual guard. The
`pages-progress` workflow also excludes RecompileX, so it cannot dispatch
Pages automatically. Other forks remain blocked and the non-fork upstream
workflow retains its previous trigger policy. The automatic layout marker has
been removed. No fork relationship is changed. Existing action references
remain full commit SHAs and permissions are unchanged.

The source-revision failure was corrected by fetching the exact upstream
packaging-definition commit into a temporary bare repository. The user later
confirmed that the official homepage is published and renders correctly. This
user observation closes the deployment milestone. A read-only request from
this Cloud session to the homepage and four companion routes was denied by
outbound network policy, so independent route status is not established here.

The matching upstream converter assets were available in release
`v0.1.6`: `web-v0.1.6.zip`, `prx-linux-v0.1.6.zip` and
`prx-windows-v0.1.6.zip` have uploaded states and published SHA-256 digests.
The existing downloader verifies those digests; the integration independently
checks release revision, archive contents and hashes. GitHub repository
The connector could not inspect Pages settings during the earlier deployment
investigation. The user has since confirmed publication. See [website
operations](WEBSITE.md) for the verified scope and remaining route-check limit.

The latest Pages failure occurred because the release metadata's source commit
was absent from this fork's Git object database. `build_web.py` now fetches
that exact upstream commit into a temporary bare repository and safely parses
the packaging file using AST. Regression tests cover malformed revisions,
fetch failure, SHA mismatch and cleanup. `bash tools/preflight_pages.sh`
reproduces the artifact assembly locally with stage-specific errors. Local
synthetic checks pass; actual release retrieval is unverified here because the
managed Cloud proxy blocks GitHub access on port 8080. Do not treat this as a
successful Pages deployment; run the documented WSL preflight first.

The local website regression checks relative assets/anchors, homepage claims,
attribution and responsive CSS without external services. All ten Pages
assembly and workflow-policy tests passed. They cover the integrated homepage,
converter, progress/history/badges, input mapper, manual checkbox, fork gates,
automatic-trigger rejection and the absence of live-layout detection. The
artifact fixture uses synthetic release binaries; separately, GitHub's
published AnyPS5 `v0.1.6` release metadata confirms the three matching
converter/library archives are available and have published SHA-256 digests.
Earlier Chromium validation loaded the assembled `/RecompileX/` fixture at
widths 320, 390, 768 and 1440, with local assets and no external requests or
page errors. The user now confirms the published homepage is live. The current
Cloud environment denied direct requests to the homepage and four companion
routes, so no new independent HTTP route verification is claimed. No further
deployment is needed for this milestone. No gameplay or foldable-display
implementation is part of website work.

### Progress against the shared task list

The project publishes routine instructions in [Development tasks](DEVELOPMENT_TASKS.md). The latest task file was read before this investigation.

### Recompilation roadmap: PRAGMATA startup after large-scale conversion

Phases A–D remain completed and physically accepted milestones. Large-scale
PRAGMATA conversion, ARM64 compilation, linking, packaging, automatic
LiveContainer installation, library loading and guest entry-point execution
are now user-reported physical milestones. Startup stops at an unresolved
branch into untranslated guest code; graphics and gameplay remain unverified.
The current P0 is general runtime branch/bridge compatibility investigation,
not further translation scalability. Separate the reported 16 duplicate SDL
Objective-C class warnings from the branch investigation until evidence links
them. The reported user-device output sizes and cache timings are summarized
at the top of this status file and in the Preview 4 draft; no release artifact
or report is mounted for independent hash verification.

Phase E's CNT `0x0100` table handling remains physically accepted for the
PRAGMATA base and DLC (43/43 records and public versions). The inspector and
plaintext extraction functionality remain preserved. Further extraction and
the self-test eligibility retest are deferred. Protected retail PFS remains
unsupported. On-screen controls remain deferred.

| Pipeline element | Established implementation | Current limitation or next stage |
| --- | --- | --- |
| Orchestration and inputs | `tools/ios/convert/Convert.*` provides the native folder-to-IPA path; the Python CLI remains the Linux reference. Persistent conversion journals recover the last compiler checkpoint; the Resume action re-enters folder/base selection and validates durable object-cache entries. | Translation is regenerated after process termination; in-flight Clang work repeats unless its object and digest were atomically published. Exact translation continuation is not implemented. |
| SELF/ELF, relinking and translation | `SelfUnwrap.*`, the C++ relinker, translator and Zydis are used by the native converter. PRAGMATA conversion was physically reported complete; an earlier report recorded 328,655 functions and 32,036,061 instructions. | The final successful attempt's generated-source inventory is not independently available; do not combine the distinct source-byte reports. |
| ARM64 compilation and linking | In-process Clang/LLD integration is physically validated. PRAGMATA compiled, linked and packaged. The first full compilation and later cache recovery are distinct attempts. | First-time compilation took about 23 h 24 min. Startup now stops after entry-point execution at an unresolved branch; no gameplay acceptance. |
| Conversion cache | New cache entries require a valid ARM64 MH_OBJECT header and matching SHA-256 sidecar; identity includes generated input, compiler version, arguments and header/image inputs. The existing `recompilex-object-cache 1` identity remains unchanged. The user reports 838 verified hits on integrated revision 6cbfb6ef95f56034d9a7ea962a9f56afbe7580f8. | The cache backup is not available to inspect in this workspace. The next app must report current hits/misses before expensive compiler jobs; old/digest-less objects are preserved and treated as misses. |
| Runtime and libraries | Native RxPlayer, runtime and validated PRX assets are imported locally and manifest-checked. | Keep runtime investigation separate until conversion reaches link/package/game launch. |
| IPA creation | `IpaArchive.*` and `GamePackage.*` provide bounded native ZIP/IPA creation. PRAGMATA packaging was physically reported successful; the report gives a 1,189,381,848-byte library, 443,485,195-byte IPA and 443,485,341-byte LiveContainer ZIP. | Artifact bytes and hashes are not available for independent verification here. The app cap is 3 GiB per member and aggregate, with ZIP32 separately capped at 4,294,967,294 bytes. These do not establish an iOS/LiveContainer loader ceiling. |
| PS5 package inspection | `PkgInspector.*` retains FIH, LIH and CNT metadata inspection and supported plaintext metadata handling. | Deferred. Protected PFS payload access remains unsupported; metadata readability does not imply conversion readiness. |

The current package inspector uses the iOS system zlib only where IPA ZIP
operations require it; Phase E adds no archive or runtime dependency. It does
not parse PFS, acquire keys, decrypt, bypass DRM, or infer protection from
header signature mode. Standalone CNT extraction is limited to named unencrypted
metadata entries, with bounded reads and transactional publication. Future
resumable full-payload work needs a cryptographic source fingerprint and
per-output revalidation. This workspace has GCC but no CMake, Clang, Xcode or
Apple SDK, so the generated Xcode target and iOS-specific coordination calls
remain uncompiled here. The next integrated platform check must use the full Codemagic
`rxprobe-toolchain-ipa` workflow after independent review and the user's manual
dispatch; it must preserve the accepted converter, update, toolchain and player
features alongside the inspector. No build has been started.

### Vulkan instance negotiation and physical validation

The previous Apple path unconditionally appended
`VK_KHR_portability_enumeration` and set
`VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR`, although the loader did not
advertise that extension. Source now queries instance extensions, leaves
unavailable optional extensions disabled, and sets the portability flag only
when that extension is enabled. Required window surface extensions remain
required. Device selection, required feature checks, the MoltenVK
portability-subset chain, and swapchain requirements were retained.

The fifth targeted AGC artifact physically validates this correction on iOS
27.3: the loader reported 18 instance extensions and did not advertise
portability enumeration; MoltenVK created a Vulkan 1.1 instance and device,
selected a graphics/compute/present queue, created a surface and three-image
swapchain, and the device rendered the publisher splash and game resources.
This is a completed Vulkan initialization/presentation milestone. A later
locale callback crash is after rendering and boot, not a Vulkan instance
failure.

The diagnostic source now logs SDL logical and drawable geometry, effective
drawable-to-logical screen scale and SDL orientation, SDL window events,
application lifecycle and display events,
Vulkan surface capabilities/current extent/transform during creation and
resize, and the presentation viewport, scissor and aspect-fit rectangle. The
SDL2 submodule directory is empty locally; its pinned source at
`74be4c2836da0940f0144d0d97852606f9ab11e9` was inspected through GitHub. That
SDL version creates a UIKit `UIWindow` with `initWithFrame:` rather than a
`UIWindowScene`, observes UIApplication lifecycle notifications, and derives
Metal `drawableSize` from view bounds and `UIScreen.nativeScale` on view layout.
Its view controller reports resize events after layout. The RxPlayer plist
supports landscape left/right, requires full screen and does not declare a
scene manifest. This is a plausible LiveContainer scene/lifecycle interaction
to measure, not a confirmed cause. The physical log also has an unbalanced
UIKit appearance-transition warning. Existing evidence contains
a requested `1920x1080` presentation extent, actual `1398x2034` drawable and
swapchain at MoltenVK content scale 3.0, and guest output `3840x2160` mapped to
`466x262`. It does not include per-launch logical bounds, layer frame, actual
UIKit `UIScreen.scale`, or resize-event history. Therefore the cause of the
later upper-left crop has not been established. The diagnostics must be
included in VideoOut and AGC binaries and checked across repeated launches and
orientation transitions before changing sizing behavior. CMake/Ninja and
Vulkan-Headers are unavailable here; C++ syntax checks cover the locale change,
not a complete device build. No remote build was initiated.

The user has since reproduced the same fifth IPA in landscape orientation and
confirmed centered fullscreen presentation when the iPhone is held landscape
before launch. Portrait-before-launch yielded upper-left rendering. This
validates the landscape-before-launch workaround; it does not yet establish
whether UIKit orientation, SDL window layout, drawable scale, or swapchain
state is the cause. This was the status before the later report of interactive
gameplay. Keep the orientation issue independent from the historical locale
callback failure; decide whether to extend the geometry diagnostics based on
further physical reproduction.

### Guest locale callback failure and targeted replacement

The crash target is a known internal libc callback written into guest-visible
locale facet vtables. Generated API bridges register public libc declarations,
but the anonymous-namespace `RetainLocale` vtable callback was not part of that
export scan. Guest indirect dispatch therefore found a host address without an
exact bridge and correctly stopped at `rx::UnknownTarget`. The fix explicitly
registers typed bridges for the internal callbacks used by classic/copy
locales, standard facets, SceV2 facets and libc++ facet vtables. Every guest
indirect call remains limited to either a translated guest module address or
an exact `rx::HostLookup` registration. The libc++ facet deletion path now
uses `rx::CallGuest` in guest mode, preserving guest ABI marshalling and
rejecting arbitrary host pointers.

`GuestLocale` now verifies the host-table registrations and drives retain,
release, destroy/delete and collate calls through `rx::CallGuestFunction`,
including a heap-owned facet's final release and deletion plus
reference-count/return-value checks. GCC 14.2 syntax-only checks passed for
`LocaleSupport.cpp`, `LibcxxLocale.cpp`, `RuneLocale.cpp`,
`LibcxxLocaleFacet.cpp` and `GuestLocale.cpp`. Full CMake/CTest and physical
validation of that specific libc artifact were not recorded. The user later
reported interactive physical gameplay; that confirms playable scenes, but the
supplied report did not identify the exact libc artifact revision, so it does
not independently attribute that result to this locale correction.

The minimum binary change for the new crash is `libc.prx`; the current
`Game.dylib` and full player are not involved. The manual Codemagic
`recompilex-libc-library` workflow builds `libs_libc` and its CMake
dependencies, writes a libc-specific manifest including the complete export
list, and retains the same iPhoneOS, deployment, SDK and recursive-submodule
checks as other builds. The Linux IPA tools now take `--library libc` and
compare actual Mach-O architecture, platform, version, dependency, install-name
and exports, as well as manifest size/hash, source ancestry and archive/member
integrity. libc permits only the exact reviewed locale bridge export additions
and rejects all other export-set changes. Replacement history can
contain multiple successive records for a library; revision order is checked
and each latest record must match the current IPA member and manifest hash.
Synthetic end-to-end tests passed for libc baseline generation from an
embedded manifest with two prior AGC replacements, libc replacement,
export-addition/removal rejection, unrelated-source rejection, hash/provenance
update, ZIP integrity and unchanged `Game.dylib`/player/AGC/runtime/other PRX
members. This does not substitute for a physical `libc.prx` validation.

### AGC-to-libc baseline recovery

The user's attempt to prepare the successful `RecompileX_1_artifacts_lib.zip`
for replacing libc in the fifth AGC IPA failed with `embedded IPA manifest
exports do not match the bundled libSceAgcDriver.prx binary`. Baseline
generation had replaced inspected exports with `null` for every non-selected
library before comparing them with the embedded manifest. The fifth IPA
already records the AGC export list from its earlier replacement, so this
rejected a valid IPA. That first defect is fixed: baseline generation retains
inspected exports through validation, verifies every previously recorded list,
preserves validated metadata and replacement history, and only leaves
unrecorded exports unset for unrelated libraries.

The user's subsequent physical-artifact diagnostic found that the bundled AGC
PRX has SHA-256
`bda2c7177fa13a87567d07a35fe24daac853fe3e0c1f3ac77740278d301fc454`, but its
embedded manifest still lists the prior 7,287 exports. Direct diagnostic
results report no missing or duplicate symbols and exactly two additions:
`_9M1E1rWbprA` and `_B5UaduP2azc`. Source history explains the stale metadata:
the older replacement writer updated the selected PRX hash and size but not
its exports; commit `e98ae05115` added the export update for future
replacements, which cannot rewrite an IPA produced by the older tool version.

The shared `tools/ios/ipa_compatibility.py` recovery policy pins this one
historical binary hash and requires 7,289 unique actual exports, the exact two
approved additions over the 7,287 prior entries, matching library metadata,
and the latest AGC replacement record. The normal baseline history checks
verify that the recorded source commit exists and follows the original source
revision. On success, baseline generation emits the complete inspected export
list and an `export_recoveries` record containing the source revision, binary
hash, prior-export count/digest and approved additions. Existing recovery
records are checked against the historical replacement they describe. While
that binary remains current, its exports and prior-list digest are rechecked;
after a later AGC replacement, the new binary must match its latest record and
complete recorded exports while the recovery marker remains anchored to its
historical record.
The external-baseline comparator permits only that verified AGC export
correction, its recovery record and the existing selected-library export
enrichment. Other manifest fields and library metadata must remain equivalent.
An IPA with stale AGC exports cannot be repacked without this verified
baseline. Future replacements write the selected binary's complete actual
export list for both AGC and libc; libc permits only the four reviewed locale
bridge additions and otherwise requires exact export compatibility.

The end-to-end regression reproduces the 7,287-to-7,289 export counts with a
correct bundled hash, stale AGC export metadata, two AGC history entries, and a
subsequent libc baseline and replacement. It verifies the corrected export
list and recovery record survive another baseline pass. It rejects unknown or
missing exports, altered binary/history hashes, invalid source provenance,
dependency changes, unauthorized recovery-record changes, and unrelated
external-manifest edits. Existing tests retain strict libc export and Mach-O
metadata checks, ZIP integrity, exact replacement bytes and unchanged
`Game.dylib`, player, runtime, AGC binary and unrelated IPA members. The
synthetic fixture substitutes its own PRX digest into a temporary copy of the
policy so it can exercise the exact hash-gated path; production code remains
pinned to the user's reported `bda2...` digest. The user has since successfully
executed recovery against the actual fifth AGC IPA in WSL, verified all 414 PRX
files, and confirmed the complete 7,289-export list. The local workspace still
does not mount that IPA or the exact PRX, so local synthetic regression and
user-side physical-file validation are distinct. No archive or binary is
committed. The implementation and WSL recipe were published in commit
`2429ba5d23dac277a18897f850c338598fc2242e` (`[skip ci]`).

### Locale correction libc export additions

After historical AGC recovery succeeded, the user's libc replacement was
blocked only by four additional exports. Demangling and source tracing identify
them as:

- `__ZN2rx6BridgeIXadL_Z30DeleteSceV2Locimp_nid_no_patchEEEEvPNS_12GuestContextE`:
  `void rx::Bridge<&DeleteSceV2Locimp_nid_no_patch>(rx::GuestContext*)`.
- `__ZN2rx6BridgeIXadL_Z31DestroySceV2Locimp_nid_no_patchEEEEvPNS_12GuestContextE`:
  `void rx::Bridge<&DestroySceV2Locimp_nid_no_patch>(rx::GuestContext*)`.
- `__ZZN2rx7PartsOfIN11GuestLocale14OutputIteratorEEERKNSt3__15arrayINS_13ArgumentClassELm2EEEvE5parts_0`:
  `rx::PartsOf<GuestLocale::OutputIterator>()::parts`.
- `__ZGVZN2rx7PartsOfIN11GuestLocale14OutputIteratorEEERKNSt3__15arrayINS_13ArgumentClassELm2EEEvE5parts_0`:
  the guard variable for that `parts` object.

The two bridge specializations are instantiated by the SceV2 locale facet
destroy/delete callback registrations in `LocaleSupport.cpp`. Those callbacks
call the existing guest `_Locimp_dtor` and allocator exports through the typed
`GuestContext` bridge. The aggregate-classification object and guard are emitted
by `rx::Bridge.hpp` for the 16-byte `GuestLocale::OutputIterator` returned by
locale time/number formatting callbacks; `PartsOf` lazily classifies it for
the guest ABI. The user-reported export diff contains only these four
additions. Source review finds no changed or removed existing export,
production `GuestLocale` consumer outside libc, other provider of these exact
C++ template symbols, or call site importing them by their new names. They are
additive implementation exports rather than replacement symbols for an
existing ABI.
No current source-level collision or interposition path was found. This audit
does not replace inspection of the user's unmounted target binary.

The replacement tool now permits only these exact four additions when
targeting `libc.prx`; removed exports, renames and any other added libc symbol
remain incompatible. Architecture, platform, SDK/deployment version,
dependencies, install name, target-manifest hash, source ancestry, replacement
history, archive integrity and unchanged IPA member checks remain active. The
locale artifact is not edited or rebuilt. Tests cover the exact four additions,
unknown additions and removed exports, including sequential AGC recovery then
libc replacement.

Historical AGC recovery records are anchored to the old replacement-history
entry and pinned historical hash. When that exact binary remains current, the
complete 7,289-export set and previous-export digest are revalidated. After a
later valid AGC replacement, its new current hash must match the latest
replacement record and its complete current export list must match the binary;
the old recovery marker remains anchored to its historical entry. A future
AGC hash therefore does not invalidate the recovery record by itself. An
end-to-end regression rotates the AGC hash, retains the marker and successfully
performs another libc replacement.

The actual `/savedata0/-saveindex` miss follows a successful mount and precedes
the callback failure in the log. No evidence connects it to the abort. The
physical log does not establish whether the missing index is required by later
save-data operations; keep it separate and test after the locale crash is
fixed.

## Environment configuration and limitations

| Component | Verified configuration |
| --- | --- |
| Linux x86-64 | Debian 13 amd64; Git, Python 3.12 and GCC 14.2 are available. CMake, Ninja and Vulkan headers are absent in this workspace. The portability negotiation helper compiled with GCC 14.2 and its standalone present/absent/missing-required cases passed; full AGC build and CTest cannot run here. |
| macOS workflow builds | This workspace is Linux and has no Xcode or Apple SDK. Workflow parsing and synthetic setup checks do not verify hosted macOS builds. The first Codemagic RxProbe build success is user-reported; no new remote build was started for the native-player update. |
| Provider documentation and account | Codemagic YAML, Xcode 26.6 image, M2 machine and pricing facts were checked against current official docs. The user reports that the personal account is connected to RecompileX and Test_Madeira-PATCHED. Bitrise support confirmed single-job ephemeral VMs, destruction after each job, repository-scoped runners and Xcode 26.6; shared cache branch scoping is absent. It is promising but remains inactive. |
| GitHub security settings | The user reports selecting approval for all external contributors, read-only default workflow permissions, and disabling Actions from creating or approving pull requests. The Actions settings endpoint is unavailable to the connected GitHub API, so these choices were not independently verified. GitHub API metadata shows `main` has no branch protection and no repository ruleset. |
| Provider scope | Codemagic is the current manual build provider with full iOS libraries/player and targeted AGC workflows. Bitrise is a promising future option but has no integration or active runner; its cache branch-scope limitation needs review. WarpBuild is discontinued. No remote build was started. |

### Codex Linux environment setup and reset readiness

The active managed environment is Debian GNU/Linux 13 (trixie), amd64, running
as an unprivileged `agent` user. The previously documented Ubuntu 24.04
installer was incompatible: its explicit OS guard exits before package
installation. No Ubuntu repository was added. CMake, Ninja, Clang 18, LLVM 18,
LLD 18 and Vulkan development tools are not on `PATH`. The environment's apt
metadata initially had no package candidates; an authorized elevated
`apt-get update` was attempted and failed with permission errors accessing
`/etc/apt/apt.conf.d/80-applied-apt-retries` and `/var/lib/apt/lists/partial`.
Thus native dependencies remain unavailable due to environment package
privileges/metadata, not an implementation failure.

`tools/install-debian13-deps.sh` is the corrected idempotent Debian setup.
It uses only configured Debian repositories, checks Debian 13/amd64, and
installs general CMake/Ninja/native dependencies before separately attempting
Vulkan and LLVM 18 packages. LLVM availability no longer blocks the general
tool install. It fails clearly rather than silently substituting another LLVM
major. The iOS conversion utility explicitly invokes `clang-18`,
`clang++-18`, `llvm-objdump-18`, `llvm-nm-18` and `ld64.lld-18`; no evidence
currently establishes that a different LLVM major is compatible, so one must
not be assumed interchangeable. LLVM 18 availability from this machine's
supported Debian repositories remains unverified because package index refresh
was denied. Vulkan validation-layer version >=1.4.335 also remains unverified.
Run the setup script from an authorized environment Install hook with package
manager privileges after ensuring its configured Debian mirrors are available.

The previous Ubuntu-only installer and its script are retained in the history
of this status document, not recommended for Debian. Project submodules remain
pinned by Git; system copies do not replace them.

### Linux Mach-O, submodule provenance and IPA utilities

`tools/ios/macho_inspect.py` now parses 32/64-bit thin Mach-O and universal
headers, validates load command and symbol-table bounds, and extracts CPU,
iPhoneOS platform/build versions, install name, dylib dependencies and defined
global symbols without Apple tools or LLVM. The legacy baseline generator and
IPA replacement utility use this shared backend; provenance, deployment/SDK,
ABI, hashes, archive integrity and unchanged-member checks remain in place.
The iOS build manifest writer also uses this backend and no longer needs
`xcrun` for binary inspection. It retains the build-time SDK version/path,
source commit, clean tracked tree, target configuration and recursive
initialized-submodule checks. Codemagic now exports its SDK version for the
manifest writer.
Recursive status handling allows an uninitialized child only when its own
committed `.gitmodules` entry says `update = none` and its status SHA exactly
matches that parent's committed gitlink. All other `-`, `+` and `U` states
remain fatal. Preflight runs immediately after recursive update and before host
tool builds; the manifest repeats the check after compilation. Generated build
summary and manifest outputs are ignored and cleared before each run so they do
not look like source changes or leave stale artifacts.
Actual test entry points are `python3 tools/ios/tests/test_macho_inspect.py`
`python3 tools/ios/tests/test_replace_ios_library_in_ipa.py`,
`python3 tools/ios/tests/test_submodule_status.py`, and
`python3 tools/ios/tests/test_manifest_generation.py <local-AGC-PRX>`.
Both IPA utility entry points pass in this checkout. Parser fixtures also pass
against the real local PRX and a copy with its symbol table stripped, proving
export-trie inspection returns 7,287 names without the symbol table. Other
fixtures cover malformed command bounds, duplicate platform commands, wrong
architecture and non-iOS platform IDs. Integration fixtures cover legacy
baseline creation, ZIP integrity, hash/provenance update, unchanged members and
ABI mismatch rejection. The full repository convention checker also passes
against `origin/main`.

The IPA compatibility allowlists in both baseline and replacement utilities
now permit `.gitignore` and `tools/install-debian13-deps.sh` changes, alongside
their existing AGC/build tooling paths. The end-to-end fixture uses distinct
baseline and target commits and confirms those changes are accepted while an
unrelated PRX source change, disconnected source ancestry and a dependency ABI
change are rejected.

The submodule status fixtures pass for initialized lines with and without
Git's optional descriptive suffix, and reject uninitialized, mismatched,
conflicted and malformed records. The end-to-end manifest test uses the
recovered real PRX in a representative clean Git checkout, runs the preflight,
generates a manifest, creates a legacy IPA baseline, and replaces the PRX while
checking the existing `Game.dylib` remains byte-identical.

The first two targeted Codemagic archives passed ZIP integrity and confirmed
successful compilation, linking and NID patching, then failed while generating
their manifests. Their PRX hashes were
`2483cb8e9ed2cfcaf5f0fde722bc2bc12692f77f1612d373f8f0db06ee9bab08` and
`bb0c76a11b1142b6e5640811381db54846ff003057a4fc351c65298b62ba2824`. The
second exposed the intentionally uninitialized `3rdparty/quickjs/test262`
submodule configured with `update = none`; the manifest checker now validates
its committed gitlink and permits only that explicit exclusion.

The third archive includes the complete manifest. It passed ZIP integrity,
manifest hash verification and independent local Mach-O inspection. Its
17,612,488-byte PRX has SHA-256
`0b2c473906d281b3518bb309e5c6a8101736060538199e3679aab61cbc3f8a57`, source
`6a5cb512ce5c9c6ff5042d4c125a688fe92a6132`, 52 recursive submodule records,
arm64 iPhoneOS, deployment 18.0, SDK 26.5, the expected install name, 21
dependencies and 7,287 dynamic exports. The third build summary records one
library built and NID-patched, with zero failed steps. The archive and binary
remain local and are not committed.

An additional local end-to-end run fed the third artifact manifest and PRX to
the legacy baseline and replacement utilities. Both accepted the manifest; ZIP
integrity passed and `Game.dylib` remained byte-identical. The actual Dreaming
Sarah IPA is not present in this workspace, so its repackaging remains pending
the user's local IPA and the full-library source revision that produced it.

## Linux extraction and local IPA replacement commands

The successful third artifact's embedded manifest and PRX can be extracted and
checked locally. Set `IPA_SOURCE_COMMIT` to the exact full-library source SHA
from the Codemagic build that produced the existing unsigned Dreaming Sarah IPA.

```bash
ARTIFACT=RecompileX_3_artifacts.zip
unzip -t "$ARTIFACT"
unzip -p "$ARTIFACT" ios-build-manifest.json > ios-build-manifest.json
unzip -p "$ARTIFACT" build-ios-agc-targeted/core/libs/libs/libSceAgcDriver.prx > libSceAgcDriver.prx
printf '%s  %s\n' 0b2c473906d281b3518bb309e5c6a8101736060538199e3679aab61cbc3f8a57 libSceAgcDriver.prx | sha256sum --check

IPA=DreamingSarah.ipa
IPA_SOURCE_COMMIT=<full-library-source-commit-from-producing-Codemagic-build>
python3 tools/ios/create-ipa-library-baseline.py \
  --ipa "$IPA" \
  --source-commit "$IPA_SOURCE_COMMIT" \
  --target-manifest ios-build-manifest.json \
  --output DreamingSarah-baseline.json

python3 tools/ios/replace-ios-library-in-ipa.py \
  --ipa "$IPA" \
  --base-manifest DreamingSarah-baseline.json \
  --target-manifest ios-build-manifest.json \
  --replacement libSceAgcDriver.prx \
  --output DreamingSarah-updated.ipa
bash tools/ios/package-unsigned-ipa.sh DreamingSarah-updated.ipa
```

The replacement tool checks provenance, ABI and archive integrity, then verifies
that `Game.dylib` and every unrelated IPA member remain byte-identical. The
actual Dreaming Sarah IPA is not in this workspace; its producing full-library
source SHA is needed to create the correct legacy baseline. No additional build
is needed for the target artifact.

Reset-readiness audit: the active `/workspace/RecompileX-main` checkout was
clean at `main`, revision `602ca87330f629735c7dca4c718bcd5866fc2cfb`, matching
published `origin/main`. The separate local `work` commit
`2cc094a7098c74c6b171b136854aa4bb58f5f092` is an ancestor of published main;
GitHub's compare endpoint reported main 47 commits ahead and zero behind. The
local-only `backup/local-main-9b895a1b8a` ref contains the targeted AGC
implementation already published on main; its only remaining tree difference
is a superseded status-file line. GitHub reports only `main` as a remote branch.
There were no uncommitted source changes. Resetting is safe for source and the
next AGC task, but removes local build trees, package caches, the virtual
environment and generated synthetic probe outputs. Those outputs are not
published and would need to be regenerated if wanted; they are not required
for the targeted Codemagic build or device retest. No game files or credentials
were uploaded, no remote build was started, and no GitHub settings were
changed.

### GitHub Actions security audit

The audit covered all 29 `.yml` workflow files. There are no `.yaml` workflows,
`workflow_call` reusable workflows, local reusable workflow invocations, or
`issue_comment` triggers. The trigger inventory includes `pull_request`,
`pull_request_target`, `workflow_run`, `push`, `workflow_dispatch`, `schedule`
and `release`. No `repository_dispatch` trigger was found.

| Area | Finding and disposition |
| --- | --- |
| `pull_request` | PR jobs can compile or test externally supplied code on GitHub-hosted runners. Their effective token is read-only under the reported default and workflow permissions; these jobs do not target Bitrise. External-run approval is selected by the user but was not independently verified. |
| `pull_request_target` | `conventions.yml`, `pr-labels.yml`, `pr-intake.yml` and `conflict-label-pr.yml` are maintenance workflows with write permissions for labels, comments or PR closure. They use the base-branch workflow/script or GitHub API; none checks out or executes PR code. The conventions job fetches the PR commit as Git objects but runs the trusted base version of the checker. These privileged workflows are retained. |
| `workflow_run` | `progress-comment.yml` reads a report artifact produced by a PR workflow, validates the artifact's PR number and head identity against the current PR, then posts its Markdown as a comment. Artifact content is not executed; it remains untrusted display content. `pages.yml` checks out `main`, is tied to successful Release runs, and has a fork guard. |
| Injection and credentials | No PR title/body, comment body, branch name or artifact data is interpolated directly into shell or JavaScript source. Values used in shell are generally passed through environment variables; PR numbers are checked before API calls. Checkout credentials are now disabled on every checkout step. No repository-managed secret references were found. `secrets.GITHUB_TOKEN` is explicitly passed to the pinned merge-conflict action with only `pull-requests:write`; other API write tokens are limited to necessary steps and narrow job permissions. |
| Cache | PR cache keys are scoped to their ref and can restore eligible base caches, but cannot write into the default-branch cache scope. No credentials or game files are intended to be cached. No default-branch cache-poisoning path was found. |
| Action supply chain | Every action reference in the workflows is now a 40-character commit SHA, including GitHub-maintained actions and third-party actions. The SHA resolves the reviewed tag revision; it does not replace code review. Dependabot continues weekly GitHub Actions updates. |
| Existing self-hosted runner | `build.yml` has a separate Linux `anyps5` runner job. It only runs for push or manual dispatch, never `pull_request`, and the `!github.event.repository.fork` condition disables it in this public fork. It is not the planned Bitrise macOS pool. |
| iOS manual workflows | RxProbe and iOS libraries remain `workflow_dispatch` only, retain their GitHub-hosted runner options/defaults, artifacts and packaging. Both jobs now require `github.ref == 'refs/heads/main'`; an alternate selected ref cannot reach the runner. No Bitrise label is exposed. |
| Permissions and concurrency | Default token permissions are read-only per the user report, but several maintenance jobs explicitly grant narrowly scoped write permissions for labeling/comments, Pages deployment, workflow dispatch or release publishing. Existing concurrency cancellation remains on PR validation/maintenance jobs; the two iOS build workflows have no cancellation group, so a later manual dispatch cannot supersede an active build. |
| Bitrise eligibility and isolation | Earlier public documentation did not specify isolation/cleanup details. Bitrise support subsequently confirmed single-job ephemeral VMs, full VM destruction after each job, repository-scoped runners and Xcode 26.6. Support also confirmed its shared cache does not enforce GitHub branch scoping. Keep it inactive and account for the cache limitation in any future security review. |

The repository is public and a personal fork. A repo-specific pool scopes the
runner to this repository but does not let GitHub enforce a workflow allowlist.
The approval setting is a gate, not a security boundary after approval. Do not
run public PR code on a Bitrise runner. Before enabling one, require written
Bitrise confirmation of runner isolation and cleanup, verify the GitHub App is
limited to this repository, protect `main` and `.github/workflows/**`, and
confirm the selected Actions settings in GitHub. Any future Bitrise job must
also use a GitHub Environment requiring approval from the repository owner;
manual dispatch and a runner label alone do not provide this approval gate.
GitHub API metadata currently shows no `main` branch protection or repository
ruleset. Keep the public PR matrix on GitHub-hosted runners. If the current
personal-account model cannot meet the required workflow restriction, leave
Bitrise disabled; a move to an organization runner-group design would require
an explicit user decision.

The Bitrise App permissions displayed during installation must be checked in
GitHub; official docs list read access to Actions/metadata/organization events
and runner management permissions. Keep machine-pool warmup scripts empty or
reviewed, minimum capacity at zero if available, and its repository scope
limited to `icbto09/RecompileX`. The app connection is user-reported and was not
changed here. The expected pool label form is
`bitrise-runner-bitrise-macos-arm64`, but confirm the actual pool/image/machine
labels in Bitrise before writing a workflow `runs-on` expression.

The selected setting that prevents Actions from creating or approving pull
requests does not restrict workflow dispatch, comments, labels, Pages dispatch
or release publishing. Those paths are controlled by their explicit workflow
permissions and triggers. Do not treat that setting as a substitute for
protecting workflow files or isolating a self-hosted runner.

Local audit validation parsed all 29 workflow YAML files with PyYAML and
checked 82 action uses across 15 distinct references; all are pinned to full
40-character SHAs. All 31 checkout steps disable persisted credentials. Static
assertions confirmed the existing iOS `workflow_dispatch` inputs, GitHub runner
selection/default, permissions and artifact fields are preserved. The changes
pin action refs, disable checkout credential persistence and add the `main`
guard. `git diff --check` and
`python3 tools/check_conventions.py --base origin/main` pass. The required
default `python3 tools/check_conventions.py` still reports the same ten
pre-existing upstream convention errors already recorded in this status; no
application source was touched. `actionlint` is unavailable in the workspace,
so workflow expression validation is limited to PyYAML parsing and static
contract checks. The trigger inventory is 9 push, 8 pull-request, 4
pull-request-target, 2 workflow-run, 11 schedule, 16 manual-dispatch and 1
release trigger declarations across the files; the publication commit uses
`[skip ci]`, and no manual dispatch will be invoked. No build or workflow
dispatch was run.

## Repository checkout results

The initial `work` checkout had uninitialized submodules. A separate clean clone
of `main` matched `2cc094a709` with 59,297 reachable commits and non-shallow history.
The separate checkout preserves the original worktree.

| Warning or condition | Significance and resolution |
| --- | --- |
| Git fetch failed through the configured proxy (`proxy port 8080` unavailable) | Local Git could not refresh `origin/main` before publication. The GitHub API confirmed main was at `ff2730087c09f590e2a289e6c6fed71e1dd111e6`; the validated change was then pushed directly by fast-forward with elevated network access. GitHub now confirms main at `c1d6fa7e72905486520a47cbdbaa183457286fa2`. |
| Sandbox proxy connection failed | Approved Cloud network access restored Git and pull request reads. |
| HTTP 403 interrupted the first recursive update after a Cairo retry | The updated policy allows `gitlab.freedesktop.org` and `chromium.googlesource.com`. The retry checked out Cairo `3909090108`, Pixman `37216a3283` and libyuv `10592b60c0`. |
| Shallow submodule histories | All 41 top-level and 10 initialized nested checkouts match their parent gitlinks. Older revisions may need another fetch. |
| QuickJS skipped `test262` | The nested module specifies `update = none`. A separate bare fetch verified commit `5ef1e5723b`. The optional suite stays uninitialized in the source tree. |
| pip disabled its unwritable cache and initially found no CMake distribution | Installation succeeded without caching through the approved proxy. |

## Completed work and relevant commit references

### RxProbe device controls and LiveContainer

The P0 offline recompilation effort now uses RxProbe as Phase A's generated
native-code control. Preserve the existing diagnostics and evidence.
The user reports RxProbe launches in LiveContainer, the scene UI is visible,
and the bundled native reference returns 42. On-device generation creates a
native ARM64 Mach-O; independent inspection confirms the random challenge and
CodeDirectory page hashes. Direct `dlopen` of the uninstalled image previously
failed with `code signature invalid` (errno 1), which remains historical. Phase
A was later physically accepted: fresh challenges packaged in unsigned IPAs,
imported and signed through LiveContainer, and returned their recorded values
natively with Airplane Mode enabled. This validates the challenge/export path,
not the complete original-PKG Dreaming Sarah acceptance test.

`tools/ios/probe/IpaArchive.*` implements portable ZIP read/write/replace,
template validation, CRC and path/type checks, bounded resource limits,
cancellation checkpoints and transactional output. RxProbe now preserves a
generated challenge in its app cache, validates the unsigned base app and
ARM64 Mach-O, embeds the challenge dylib and JSON metadata, writes/verifies
the IPA and LiveContainer ZIP, and shares the artifacts with an integrity
record. On relaunch, packaged mode reads the expected challenge and calls
`_rx_probe` from the embedded generated image; only a native return matching
that challenge reports PASS. Interpreter output is not used. The user guide
in [IOS.md](IOS.md#phase-a-challenge-ipa-validation) contains the manual
build and device test sequence.

Implementation `a4d0fa7b01d2a431fd10490d7287c7a19d1fd599` adds a scene
delegate and a window attached to the connecting UIWindowScene. The original
frame-only window lacked an explicit scene. LiveContainer's
[UIKit compatibility code](https://github.com/LiveContainer/LiveContainer/blob/5c4900e1f20d802c043646f55c93c66dcd131db0/TweakLoader/UIKit%2BGuestHooks.m)
specifically mentions black screens in older apps missing the scene
configuration callback. This makes scene attachment a plausible cause.
RxProbe uses public UIKit APIs, retaining a legacy launch path if there is
no scene manifest. Launch, scene connection and visible UI are separate
markers. If the screen remains black, check the last marker in
`Documents/last-stage.txt` or the local console. Absence of a marker alone
does not establish a signing failure.

Use the unsigned IPA challenge test documented in
[IOS.md](IOS.md#phase-a-challenge-ipa-validation). It checks the bundled
reference, generates a fresh challenge, packages it, exports through Files,
and delegates app signing to LiveContainer. Preserve the local report and
installed-image hash; do not classify direct loading of the uninstalled
generated dylib as success. No automatic upload is configured. Record any
dyld or system policy diagnostics before assigning a cause. Apple's
[app code signing process](https://support.apple.com/guide/security/app-code-signing-process-sec7c917bf14/web)
describes checks on loaded libraries and signing teams. An ad hoc digest
has no developer identity and cannot establish platform trust.

### Independent signature audit

Compared the writer with Apple's [Mach-O loader definitions](https://github.com/apple-oss-distributions/xnu/blob/main/EXTERNAL_HEADERS/mach-o/loader.h),
[XNU signature structures](https://github.com/apple-oss-distributions/xnu/blob/main/osfmk/kern/cs_blobs.h)
and [Security CodeDirectory](https://github.com/apple-oss-distributions/Security/blob/main/OSX/libsecurity_codesigning/lib/codedirectory.h).
The Linux fixture is a thin ARM64 iOS 18 dylib with 11 load commands.
LLVM resolves `_rx_probe` at 0x4000. Executable text spans [0, 0x8000).
Read-only linkedit ends at EOF, 0x8270. LC_CODE_SIGNATURE matches the
reported 16-byte aligned range. The big-endian SuperBlob uses 504 of 512
bytes, followed by eight zero bytes. Its index points to a 448-byte
CodeDirectory at +36, 12-byte empty requirements set at +484 and eight-byte
empty CMS wrapper at +496. The identifier begins at +88 within the directory.
Hash offset 160 follows the requirements digest and zero Info slot. Code limit
0x8070 covers eight full 4096-byte pages and a final 112 bytes. Executable
segment flags are zero. The linker/ad hoc flags carry no team or CMS identity.
No defect was found in these checked fields. The signer was left intact.

Independent Python hashlib checks verified every code slot and the embedded
requirements where present. Comparison inputs were ARM64 slices inspected
locally, with no third-party binaries added to the repository.

| Image | CodeDirectory | Flags | SHA-256 pages | CMS bytes |
| --- | --- | --- | --- | --- |
| RxProbe, challenge 42 | 0x20400 | 0x20002 | 9 × 4 KiB | 0 |
| LLVM 19 LLD iOS control | 0x20400 | 0x20002 | 9 × 4 KiB | 0 |
| [Sentry 8.36.0](https://github.com/getsentry/sentry-cocoa/releases/tag/8.36.0) dynamic iOS Simulator | 0x20400 | 0x2 | 513 × 4 KiB | 0 |
| [Sparkle 2.11.0](https://github.com/sparkle-project/Sparkle/releases/tag/2.11.0) macOS distribution framework | 0x20500 | 0x10002 | 28 × 16 KiB | 0 |
| [Rectangle 2.0.5](https://github.com/rxhanson/Rectangle/releases/tag/v2.0.5) embedded Sparkle, macOS Developer ID | 0x20500 | 0x10000 | 28 × 16 KiB | 8973 |

The three Apple-linked slices report TOOL_LD. Sentry's device framework
was unsigned. OpenSSL verified the detached Developer ID CMS over its
CodeDirectory. A separate cryptographic check verified the leaf and issuer
signatures against the Apple Root CA fingerprint. Generic OpenSSL trust
validation stopped at an unhandled critical Apple extension. These comparisons
do not establish device acceptance. The same-team signed iOS reference and
Apple `codesign --verify --strict --verbose=4` checks on a Mac remain pending.
For a signed reference compare `codesign -d --verbose=4` on both the app and
its embedded framework, including team, flags and authority.

The user directed RecompileX to remain a native recompilation project. C++ is
the reference backend. Continue evaluating LLVM IR recompilation and direct
ARM64 machine-code generation, with the goal of fully offline on-device Mach-O
generation and execution through supported signing and loading mechanisms.
Investigate LiveContainer compatibility alongside standalone installation.
The direct uninstalled-image signature rejection remains unexplained, and the
available evidence does not establish a platform restriction. The next test
uses LiveContainer's supported app signing path; compare the original and
installed image hashes and require a matching native return before drawing
conclusions about generated-code execution.

The two-instruction MOVZ/RET interpreter is an independent diagnostic control.
It checks generated ARM64 instruction data when native loading fails. Keep its
result labeled as interpreted. Do not expand it into a guest execution engine,
select it as an offline backend, or pursue conventional emulation. Unicorn
remains a host-side test tool for the synthetic native code samples.

### Provider retirement and replacement investigation

Removed the retired provider's account/project metadata, custom build
profiles, ignore rules, standalone Linux submission workflow and its root-only
package manifest and documentation. The independent input-mapper manifest
remains. Shared native scripts, GitHub-hosted iOS workflows, runner choices,
unsigned IPA packaging and artifact upload steps remain intact. No application
source or unrelated build workflow was changed.

The prior GitHub Actions security review remains in [IOS.md](IOS.md) and
the audit section above. Preserve full-SHA action pins, disabled checkout
credential persistence, least-privilege permissions and the `main` guards.
Codemagic is now the primary alternative build provider. The user reports its
personal account is connected to RecompileX and Test_Madeira-PATCHED. Bitrise
Build Hub remains on hold pending its support response; WarpBuild is
discontinued for personal accounts. No provider build was started.

### Manual RxProbe build workflow

The next supplied run at `84e99bb01d` completed the Xcode build successfully.
Packaging then failed because Apple lipo treated the executable path after
`-verify_arch arm64` as another architecture name. The corrected command is
`xcrun lipo "$app/RxProbe" -verify_arch arm64`. Local LLVM lipo verification
accepted a synthetic ARM64 Mach-O and rejected an x86-64 requirement for that
same image. Workflow YAML and shell syntax passed. The convention check passed
against main and reproduced the ten existing upstream findings.
This earlier GitHub run did not verify packaging or execution.

Run `49241720741` on `40082a31bb` was cancelled while queued. The corrected
workflow has not produced an IPA. Another manual run requires explicit user request.

The manual run at `8d2b43ec88` exited 65 while linking RxProbe. Xcode wrote
`libprobe_image.a` under the runner's temporary directory because the workflow
overrode `CONFIGURATION_BUILD_DIR`. CMake's linker command expected the archive
in `build-rx-probe/Release-iphoneos`. Removing the override lets Xcode use
the generated project paths. Packaging now reads `RxProbe.app` from that same
directory. Two integer narrowing warnings in `Probe.cpp` were nonfatal.

GitHub's Actions API also reports that user-started run `49346825118` on
`98a06ddefaf3` ended with its job cancelled and no artifact. The API exposed no
job logs or cancellation reason, so this run does not establish whether another
provider would reduce the queue delay. No run was started by this investigation.

Local checks verified the manual trigger, shell syntax and agreement with
the linker path in the log. A synthetic app fixture passed ZIP integrity
and layout checks using Linux copy tools. The Apple metadata and architecture
checks and device run needed Apple hardware at that milestone.

The workflow **RxProbe unsigned IPA** uses only `workflow_dispatch` and offers
the supported GitHub-hosted runner choices, defaulting to `macos-15`. It
configures `tools/ios/probe` with Xcode for ARM64 and iOS 18, disables code
signing, builds the Release app and checks its executable, architecture and
bundle metadata before packaging `Payload/RxProbe.app`. It uploads
`RxProbe-unsigned.ipa` and `RxProbe-unsigned.zip` together in the
`RxProbe-unsigned` artifact for 14 days. The ZIP is created by the shared
packaging helper and contains the same IPA bytes as the direct artifact.
Repository permissions are limited to reading contents.

After explicit authorization for a build, select this workflow in GitHub Actions,
choose the desired branch and runner, and use **Run workflow**. Download the
artifact and sign the app through the intended device installation method
before testing. Publishing the workflow uses `[skip ci]`. Its trigger and the
existing push workflow triggers were reviewed. Local validation covered YAML,
shell syntax, a Release host build and generation of a synthetic dylib. An
Apple runner and physical iPhone are required to verify the IPA and device
execution.

### Codemagic native build workflows

Added root-level `codemagic.yaml` with independently selectable **RxProbe
unsigned IPA** (`rxprobe-unsigned-ipa`) and **RecompileX iOS libraries**
(`recompilex-ios-libraries`) workflows. Both use Codemagic's free personal
`mac_mini_m2` instance and stable Xcode 26.6. The IPA workflow is limited to
30 minutes; the full libraries workflow is capped at the schema maximum of 120
minutes. Both target iOS ARM64 at deployment target 18.0, and neither requires
signing credentials, a publishing integration or additional application
frameworks.

The file defines no automatic `triggering` events or `publishing` section. The
shared Codemagic preflight requires a manual UI/API build source, the connected
`icbto09/RecompileX` repository, branch `main`, no tag or pull request, and a
commit matching the current public `origin/main` head. It also checks Apple
Silicon host architecture, selected Xcode 26.6 and the iPhoneOS SDK before
build steps begin. This fails closed if the user selects another branch or a
stale revision.

RxProbe reuses `tools/ios/build-rx-probe.sh` and exposes both
`RxProbe-unsigned.ipa` and `RxProbe-unsigned.zip` as downloadable artifacts. The
libraries workflow recursively initializes submodules, uses the existing
host-tool and FFmpeg scripts, configures the existing iOS CMake/Ninja build,
then builds `rx_player` and `rx_runtime`. The provider-neutral
`tools/ios/fetch-moltenvk.sh`, `tools/ios/build-codemagic-player.sh` and
`tools/ios/package-player.sh` produce `RxPlayer-unsigned.ipa` and its verified
`RxPlayer-unsigned.zip`. The package contains the 414 PRX libraries, runtime
and MoltenVK; the game-specific `Game.dylib` is still added locally by
`tools/ios/convert_game.py`. `tools/ios/build-host-tools.sh` now honors
`IOS_BUILD_JOBS`; Codemagic limits host and target parallelism to three jobs.
Its cache directories are scoped by ARM64/M2 and Xcode 26.6. ccache checks
compiler content; FFmpeg cache reuse requires a fingerprint of the FFmpeg
submodule, patch, triplet, packaging/build scripts, Xcode build, SDK and Clang.
The FFmpeg fingerprint also includes the CMake version used by vcpkg. The vcpkg work tree is separately cached for the same host/toolchain path.

Current official Codemagic documentation (docs repository revision
`bd22d4a4d822de49181278a8ac799f2b3bedd6ee`) documents the root `codemagic.yaml`
format, manual **Start new build** procedure, `mac_mini_m2`, stable Xcode 26.6
(image build 17F113 with iOS 26.5), `max_build_duration` up to 120 minutes and
500 monthly free M2 minutes for personal accounts at the time of that older
documentation review. The user subsequently reports the allowance is now 250
minutes/month; use the lower current budget. The prior documentation states
that minutes reset on the first of the month and do not apply to Teams. The versioned Xcode image lists
an 8-core M2 with 12 GB RAM; the general pricing table reports 8 GB, so three
compile jobs are a conservative setting. Apple Clang is the LLVM toolchain
provided by Xcode. The iOS-target CMake configuration does not require a
separate Homebrew LLVM package.

Local validation parsed the YAML, checked both workflow contracts, manual-only
structure, machine/Xcode/target/timeouts, cache paths and artifacts; shell
syntax checks passed. The trusted-context guard rejected a simulated webhook.
The official JSON schema endpoint could not be downloaded through the Cloud
workspace proxy (`proxy port 8080` unavailable), and the schema is not hosted in
the fetched docs repository. Codemagic's dashboard YAML editor validates this
schema after the file is published. This Linux workspace has no macOS, Xcode or
iPhoneOS SDK, so neither workflow can be built locally. The user subsequently confirmed a successful
Codemagic ZIP download and standalone installation.

The user reports that the first RxProbe build completed successfully. Its IPA
artifact opened the iOS installation mechanism when downloaded through Safari
on iPhone, rather than being saved as a file. The shared ZIP wrapper below is
the delivery fix. The user confirmed the ZIP worked on iPhone. The libraries
workflow remains selectable as **RecompileX iOS libraries** and is now the path
for the updated native player. No build was initiated for this update. The next
user-started run must use the trusted published `main` head, retain the
guest-aware formatting correction, and provide the PRX/runtime/player
artifacts needed for local Dreaming Sarah conversion.

The implementation was published directly to `main` as
`b5466fa82c140da69aa618d2c637d1584eae09b4` (`build(ios): add Codemagic native
workflows [skip ci]`). The GitHub API confirmed that revision as `main` and
reported no push-triggered GitHub Actions runs for it. This status finalization
is a separate follow-up commit; no GitHub or Codemagic build was started.

### Shared unsigned IPA ZIP delivery

Added `tools/ios/package-unsigned-ipa.sh`, called by the provider-independent
`tools/ios/build-rx-probe.sh` after the existing unsigned IPA package has been
validated. The helper creates `RxProbe-unsigned.zip`, checks ZIP integrity, and
compares the enclosed `.ipa` with the original using `cmp`. GitHub Actions
keeps the existing `RxProbe-unsigned` artifact name and now includes both the
`.ipa` and `.zip`; Codemagic exposes both files as build artifacts. Future
supported unsigned IPA workflows should call the same helper and upload both
files.

The user reports that the first Codemagic RxProbe build completed successfully.
Safari on iPhone invoked the iOS installation flow when the IPA artifact was
downloaded directly. The ZIP is intended for iPhone Safari downloads; the
enclosed IPA remains byte-for-byte identical. A synthetic 4,384-byte IPA
fixture passed ZIP integrity and byte comparison; both SHA-256 values were
`147528359c3b109e0adb2198232f59583a7ab4f2c7e5fbdd17f0c69eab5218db`. The
compile, code-signing-disabled, manual-trigger, trusted-main and permissions
settings are unchanged. No remote build was started for this update, preserving
remaining Codemagic free minutes.

Local validation parsed the GitHub and Codemagic YAML and confirmed both artifact
paths while preserving `workflow_dispatch`-only GitHub execution and Codemagic's
no-trigger/no-publishing configuration. `bash -n` passed for the shared helper
and build script, and `git diff --check` passed. The default convention checker
reports the same ten pre-existing errors; `python3 tools/check_conventions.py
--base origin/main` passes.

The packaging implementation and shared status/task documentation were
fast-forward published to `main` in
`d0310bdbd4e3d22b3eba56e4b0e1e7f5b2174ea6` with `[skip ci]`. The GitHub API
confirmed that commit as the `main` head and reported no push-triggered Actions
runs. This status follow-up records the publication result; no remote build was
started.

### Native iOS player P0 readiness (earlier status snapshot)

At that point, the priority was a playable native Dreaming Sarah proof of
concept. The December 15, 2026 gameplay milestone recorded above supersedes
that readiness snapshot.
The existing `core/recompiler/player/Player.mm` remains the general player:
it opens `Documents/app0`, loads `Frameworks/Game.dylib`, points SDL and the
guest libraries at bundled MoltenVK, and starts the guest through the native
recompiler entry points. No game-specific player path or interpreter backend
was added. The two-instruction interpreter remains only the independent ARM64
diagnostic control.

The Apple guest-aware formatting correction is present on `main` in
`6790659f15` (`fix(libc): parse guest va_list on Apple [skip ci]`).
`core/libs/prx/libc/src/Formatting.cpp` now routes explicit guest `vsnprintf`
and related formatting/scanning calls through the PS5 System V argument record;
native variadic wrappers retain their native `va_list` path. The existing
mixed integer, string, pointer, floating-point, dynamic width/precision,
register-exhaustion, stack and mixed-type regression coverage remains in the
checkout. The Codemagic preflight selects the published `main` commit, so the
next iOS build will include this correction.

The Codemagic **RecompileX iOS libraries** workflow now performs the complete
player preparation on the M2/Xcode 26.6 image: recursive submodules, host
generators, iOS FFmpeg, all PRX libraries, `librx_runtime.dylib`, `rx_player`,
`rx_runtime`, MoltenVK v1.4.2, and the unsigned player IPA. The shared package
checks the required runtime, MoltenVK and PRX set, then publishes both
`RxPlayer-unsigned.ipa` and `RxPlayer-unsigned.zip`. GitHub's iOS workflow uses
the same MoltenVK fetch and ZIP helper while preserving its runner dropdown,
manual dispatch and artifact name.

The remaining end-to-end procedure is:

1. The user starts **RecompileX iOS libraries** manually in Codemagic on
   branch `main`; no provider build is started by this workspace.
2. Download the PRX/runtime/player artifacts. Keep the game directory and
   decrypted `eboot.bin` on the conversion Mac or Linux PC.
3. Run `tools/ios/convert_game.py --game <local game> --libs <unzipped
   artifact> --out <local output>`. It relinks and recompiles the guest into
   `Game.dylib`, inserts it into the player IPA and leaves game data local.
4. Install the resulting title IPA using the user's supported signing path,
   including LiveContainer when selected. Place the local game data at the
   app's `Documents/app0` and launch it.
5. Record whether the app reaches guest startup, first rendered frame and
   playable input. Preserve `Documents/player.log` and device diagnostics
   locally; do not upload them automatically.

This Linux workspace can validate scripts, YAML, package contents and the
formatting source but cannot verify Xcode, Mach-O loading or first-frame
execution. A user-initiated Codemagic build and physical iPhone test are the
only remaining gates for this P0. RxProbe signature and LiveContainer probe
comparison remain preserved but deferred until the player milestone has
evidence.

The player packaging milestone is committed locally as
`040013015268701e409887ccb74b3155107e0708`
(`build(ios): prepare native player packaging [skip ci]`) and is published on
`main`. The status follow-up is `d025a61d0aaa06e0f328435bb7705e9a55e9b767`
(`docs(dev): record native player milestone [skip ci]`). Both commits were
fast-forward pushed; no GitHub Actions or Codemagic build was initiated.

### Selectable macOS build runners

Both `.github/workflows/ios-libs.yml` and `.github/workflows/rx-probe.yml`
now expose `macos-15`, `macos-26`, `macos-15-intel` and `macos-26-intel` as
manual dispatch choices. `macos-15` remains the default. Existing iOS libraries
inputs, artifact names, IPA packaging and `workflow_dispatch`-only triggers are
preserved. No third-party option is exposed while Bitrise runner security and
pool configuration remain unverified.

GitHub's current [standard hosted runner table](https://github.com/github/docs/blob/main/data/reusables/actions/supported-github-runners.md)
lists these labels for public and private repositories. Its current profiles
are Apple Silicon M1 ARM64 with 3 vCPU and 7 GB RAM, and Intel x86-64 with 4
vCPU and 14 GB RAM. The runner setup verifies the selected label against the
observed host architecture, reports the selected Xcode and iPhoneOS SDK, and
exports the fixed ARM64 / iOS 18.0 target. Host tools are built natively;
target architecture does not follow the host.

FFmpeg and ccache keys now include a host/toolchain fingerprint covering the
runner label and architecture, macOS build, Xcode build, iOS SDK, Clang, CMake
and Homebrew tool versions. Dependency inputs include recursive submodule
revisions and FFmpeg's patch, triplet, build script and packaging script.
`docs/dev/IOS.md` describes the options, host/target distinction and selection
procedure.

Both workflows previously used a same-ref concurrency group with
`cancel-in-progress: true`. GitHub can cancel a running job when another run
enters that group, so this setting could explain a cancellation. The API
history shows canceled runs but does not attribute the cancellation source.
These groups were removed; manually started runs can now overlap and consume
separate runners.

Local checks parsed both workflow files and asserted the manual triggers, all
four choices, `macos-15` default and absence of concurrency groups. Embedded
workflow scripts and `prepare-hosted-runner.sh` passed `bash -n`. A synthetic
setup harness exercised ARM64 and Intel host detection, the fixed ARM64/iOS
18.0 target and rejection of a label/architecture mismatch. The required
`python3 tools/check_conventions.py --base origin/main` passed. Its default
upstream comparison still reports the ten documented pre-existing errors;
there were no additional findings. `git diff --check` passed. `actionlint` is
not installed in this workspace; YAML syntax and the workflow input/trigger
contract were checked with PyYAML and explicit assertions.

These checks do not execute Xcode, configure against an Apple SDK, or build on
macOS. The four hosted labels' actual end-to-end iOS builds remain unverified
until a user starts the manual workflows. Implementation commit
`51649edf77` was pushed to main with `[skip ci]`. The edited workflow files
remain manual-dispatch-only; the repository-wide push trigger review was
completed before publication. No CI workflow was started.



The previous publications were `87801e10fc` (environment) and `1b5f933486`
(relinker and host experiments). This main update includes the following
changes, each marked `[skip ci]`. No Apple build or device run is implied.

| Commit | Scope |
| --- | --- |
| `53df6335d5` | Apple arena sharing, direct memory errors, diagnostics and regression tests |
| `f3f0c238e1` | Native variadic reference for the optimized bridge tests |
| `6f61c23308` | Standalone [iOS probe](../../tools/ios/probe) and host generator |
| `0415fed687` | Largest host mapping bounds at Apple arena startup |

### P0 guest va_list fix

The explicit guest formatting and scanning changes and synthetic SysV argument
fixture are validated locally and published in `6790659f1571bd0b8f0eb859b79eb5dccfd6511e`
with `[skip ci]`. Physical iPhone verification remains pending.

### Dreaming Sarah AGC crash evidence before correction

The user reports the latest locally recompiled Dreaming Sarah IPA installs and
executes native ARM64 through LiveContainer on iOS 27.3. Guest arena setup and
the first direct guest mapping at `0x7000000000`, length/alignment `0x10000`,
succeed. Guest startup, save-data directory search, SAVEDATA00 mount at
`/savedata0`, and unmount succeed. The previous `vsnprintf` crash is no longer
observed. Native execution reaches AGC shader creation. These are user-reported
physical-device findings; they do not yet meet the playable-game acceptance
criterion.

At the time of the device report, the crash was `EXC_CRASH/SIGABRT`, thread 13, from uncaught
`std::runtime_error`: “the AGC driver memory was not mapped at its fixed
address.” The call chain is native guest code → `rx::Bridge<&sceAgcCreateShader>`
→ `sceAgcCreateShader` → `AgcDriverRegisterShader_nid_postfix` →
`Driver::Get()` / `Driver::Driver()` → `MapDriverMemory()`.

Source inspection finds an Apple-only fixed mapping. `DriverMemory.hpp` sets
`MacOsDriverMemoryBase` to `0xee0000000` and `DriverMemorySpan` to 2 MiB.
`MapDriverMemory()` requests that exact base and span, read/write protection,
`MAP_PRIVATE | MAP_ANONYMOUS`, fd -1 and offset 0. It does not use
`MAP_FIXED`; it accepts only an exact returned address and unmaps a different
address before throwing. Unlike the non-Apple path, it does not use
`MAP_FIXED_NOREPLACE`. It then registers the range in `GuestAllocations` and
write-watch state. `FsTableAddress` retargets PS5 address `0xfe0040000` into
this Apple range. No runtime evidence yet distinguishes an occupied address,
reservation conflict, host address-space limit, or another `mmap` behavior.

The subsequent arena/address audit and correction are recorded in the section
below. The correction preserves exact guest addressing, records mapping errors,
and leaves neighboring SDL class warnings as an independent issue. ABI/source
review concluded that the existing `Game.dylib` can be reused with the updated
AGC PRX; the targeted build and replacement tool below implement that path.

### AGC fixed guest mapping correction

The first failure was caused by bypassing the guest arena. On Apple,
`MapDriverMemory()` passed `0xee0000000` to plain `mmap` as a nonbinding hint.
The guest arena has already reserved its available address range with
inaccessible placeholders. If the hint lands on one of those reservations,
Darwin can return a different address; the code then unmapped that result and
threw. The AGC guest contract still requires its 2 MiB PS5 driver range at the
retargeted exact address, so accepting the alternate result would corrupt
address semantics.

The Apple path now claims the exact fixed guest range through
`GuestArenaAllocateFromHint_nid_postfix` and commits it using the existing
`GuestArenaCommit_nid_postfix` path. That path checks arena ownership and maps
over the reserved placeholder with the existing fixed guest mapping semantics.
If the exact address is occupied, the code releases the candidate and reports
the requested and candidate addresses instead of claiming success. Diagnostics
include requested address, byte count, alignment, read/write protection, arena
bounds, host-region overlap, actual address and system error where available.
The Linux and Windows paths are unchanged.

The existing `ComputeFsTableCalls` regression now checks that the full 2 MiB
driver range is accessible at the required guest address before examining the
FS table and executing its shader call. This tests the fixed-address memory
contract in the existing AGC integration test. Local execution is unavailable
in this workspace: the existing build directory is only a standalone recompiler
build, and CMake/Ninja plus Vulkan test dependencies are absent. The source and
test changes pass `git diff --check`; an Apple build/device run remains required
to validate the Darwin placeholder replacement path.

The remaining address consumers were audited: `RetargetPs5DriverMemory` is
used by shader table-call pointer rewriting and refusal of unsupported
table-call splitting; both preserve the same fixed retargeted range. No other
AGC constants in the checked source independently assume this range. The FS
table pointer returned by the entry point and its shader-visible table, routine
table and routine all remain offsets within the 2 MiB allocation. This supports
using the guest arena's exact address and protection machinery without changing
shader or GPU address translation.

The correction changes only `libSceAgcDriver` memory mapping and diagnostics;
it does not change the generated game image, guest ABI, bridge layout or other
PRX interfaces. The existing Dreaming Sarah `Game.dylib` can therefore be
reused with updated `libSceAgcDriver.prx`; the unchanged library/runtime/player
artifacts can be retained if packaging is done from the original bundle with
only the updated PRX replaced. No game recompilation is needed. The next device
test must capture the new mapping diagnostics and verify shader creation,
rendering and input before the current P0 is complete.

The correction and focused regression assertion were published in
`5c11eb208e16c34c95effa365b7fb1c037d6f491`
(`fix(agc): map driver memory through guest arena [skip ci]`). The local build
and Vulkan integration test could not run because this workspace lacks
CMake/Ninja and the AGC test dependencies. No Codemagic or GitHub Actions build
was started; an iPhone test remains necessary before the correction is
considered verified.

### Latest AGC address conflict and relocation

The user's 2026-12-15 LiveContainer report confirms the updated
`MapDriverMemory()` implementation runs on the iPhone, but the fixed address
still collides with the arena's reserved range. The IPS report is
`EXC_CRASH/SIGABRT`, faulting thread 13, through
`AgcDriver::DriverDetail::MapDriverMemory()` → `Driver::Driver()` →
`Driver::Get()` → `AgcDriverRegisterShader_nid_postfix()` →
`sceAgcCreateShader()`. The player log confirms guest arena setup, SAVEDATA00
search/mount/unmount, then an AGC mapping request at `0xee0000000`, length and
alignment `0x200000`, read/write, `overlapHost=1`; the nearest candidate was
`0x7000400000`, and the fixed-address exception terminated the process.

`GuestArena.cpp` defines the system-reserved interval as
`[0x7ffffc000, 0x1000000000)` and inserts it in both `_used` and
`_hostRegions` at startup. The prior Apple address `0xee0000000` lies within
that interval. The `overlapHost` query checks the combined `_hostRegions`
list, so it can report this arena exclusion even when no host mapping occupies
the requested pages. The device log does not enumerate each range and therefore
cannot prove whether macOS also maps those exact pages. The code does not
attempt to overwrite them.

The original PS5 driver range at `0xfe0000000` is consumed as a shader table
pointer and by the static-buffer table. The Apple-only `0xee0000000` address
was a host-side relocation choice, not the address returned by the guest API.
The existing shader path already identifies table-call constants in the PS5
range and rewrites them through `RetargetTableCallPointer`; the static-table
entry point returns the address used by the library. The guest arena's normal
allocation model exposes host pointers as guest pointers, and the FS table's
routine pointers are stored in that same range. These consumers allow the
host-side base to move while retaining pointer identity in guest-visible data,
shader code and graphics memory tracking.

The current source allocates the 2 MiB range from `GuestArena` with 2 MiB
alignment, commits it using the arena's existing read/write path, initializes
the FS table and routine relative to the returned base, and publishes that
base to the Apple shader-pointer rewriter. Shader constants, user-data table
pointers, nested descriptor pointers, table-entry targets and user-data call
targets are rebased before the driver reads or links their callees. For linked
user-data calls, the pointer words are copied before rebasing; the prepared
request retains ownership of the copy, and guest register storage is left
unchanged. The compile-time relocation helper accepts a target base for
boundary tests; the runtime helper maps only addresses within the original PS5
span. The standalone helper regression checks the relocated user-data pointer,
unchanged neighboring registers and source storage, and rejection of an
out-of-range pointer pair. The AGC integration regression checks the old
reserved base, selected-range alignment/accessibility, no overlap with host
regions, runtime and boundary pointer relocation, FS-table/base consistency,
write-watch coverage and the compute call through the table. A complete
user-data-path dispatch remains unverified on device. The static-buffer
regression obtains the table through the real driver entry point. No
title-specific address, overwrite mapping or failure suppression is used.

Only production files in `libSceAgcDriver` change, so the minimum native
artifact rebuild is `libSceAgcDriver.prx`. `libSceAgc`, libc, the compiled
`Game.dylib` and other compatible IPA members do not need rebuilding. The
targeted IPA replacement workflow remains usable after its source provenance
and ABI checks pass. Duplicate SDL Objective-C class warnings are separate;
the supplied crash stack attributes this termination to the uncaught AGC
mapping exception and does not establish a connection to those warnings.

Available local checks: the relocation and user-data helper compiled with
`g++ -std=c++20 -Wall -Wextra -Werror` and passed compile-time and runtime
boundary assertions; the `PreparedShaderInvocation` owner overload passed a
standalone syntax check; `StaticBuffer.cpp` passed `g++ -fsyntax-only` for its
Apple conditional path; `git diff --check`, `tools/debt_fold.py --check` and
`tools/check_conventions.py` passed. A syntax-only check of
`ComputeFsTableCalls.cpp` stops at the missing `vulkan/vulkan.h` header; the
`3rdparty/Vulkan-Headers` submodule is uninitialized. Full AGC CTest execution
is unavailable because CMake and Ninja are absent. The documented Debian
installer was attempted with elevated tool access but exited with `sudo is
required`; this container remains the unprivileged `agent` user with no sudo.
The required-function overlap check could not query GitHub GraphQL because the
proxy denied its connection (`socket: operation not permitted`). The fourth
Codemagic targeted PRX was repackaged, installed and physically tested through
LiveContainer. Device logs confirm relocatable guest memory at `0x7000400000`,
2 MiB size/alignment and `overlapHost=0`. At that stage startup failed because
`VK_KHR_portability_enumeration` was unavailable. The fifth artifact later
physically validated the supported-only negotiation, rendered the publisher
splash and loaded game resources. The user subsequently reported interactive
physical gameplay, so the earlier locale abort is a historical diagnostic
rather than the current gameplay status.

### Targeted replacement ABI and ownership review

The third targeted AGC artifact was installed and physically tested. That
completed run confirmed save-data discovery/mount/unmount and entry into
`sceAgcCreateShader`, then exposed the fixed `0xee0000000` mapping failure on
thread 13. The fourth artifact from `1665abf6010f38176fbd21bbae5ad5d65d267c79`
contains the relocation implementation and was independently verified,
repackaged and physically tested; its mapped allocation now succeeds at
`0x7000400000`. At that time the next issue was Vulkan instance creation. The
fifth artifact later cleared Vulkan initialization and reached rendered game
resources. The user subsequently reported interactive gameplay, so the earlier
locale abort is historical rather than the current gameplay status.

`shader_recompiler_agc_driver` is a CMake `STATIC` target. CMake links it
`PRIVATE` into `libSceAgcDriver`, which is the target PRX. `GuestContext` is
consumed by the statically linked recompiler and AGC driver implementation; it
does not cross the `libSceAgcDriver` shared-library boundary. To keep its
layout unchanged anyway, the `userDataOwner` field was removed from
`Recompiler.hpp`. Ownership now lives in the private state of
`PreparedShaderInvocation`, declared in
`Optimization/include/Optimization/ResourceProgram.hpp`. The invocation keeps
the relocated vector alive with its request span through cached artifact reuse
and copies used for asynchronous work. The draw-prebuild path also retains its
`OwnedRecompileRequest` for the full worker lifetime. The relocated register
words are a private snapshot; guest-owned register storage is not modified.

The source allowlist in both IPA utilities admits exactly two additional
paths: the static shader-recompiler header that participates in building the
target PRX, and `core/libs/prx/libSceAgc/tests/StaticBuffer.cpp`, which is a
test-only executable source and does not enter `libSceAgc.prx`. No general
shader-recompiler or `libSceAgc` production path was added. The end-to-end
fixture accepts those exact source changes and rejects changes to the public
`Recompiler.hpp` or `libSceAgc` production implementation. Comparing the
current tree with the supplied IPA revision
`abb1ee929055b745966af8a4d634b5a0ea01b092` finds 26 changed paths, no
third-party submodule changes, and zero paths outside the targeted allowlist.

The AGC table-call fixture now exercises both a literal FS-table address and a
PS5 FS-table address supplied through user data, which exercises CPU-side
callee linking and invocation-side pointer ownership after relocation. The
prepared-shader regression verifies that a copied invocation retains the
user-data owner after the caller releases it. The replacement, Mach-O and
submodule Python regression entry points, `tools/check_conventions.py`,
`tools/debt_fold.py --check` and `git diff --check` pass. The added C++ GPU
tests could not be compiled or run here: CMake, Ninja, Clang and Vulkan headers
are absent. The fourth artifact was validated against its manifest and then
used in a real-PRX end-to-end IPA replacement fixture with the third artifact
as its baseline. The ordinary sandboxed overlap lookup was blocked by proxy
port 8080. Its authorized
elevated read-only retry completed across 1,029 open PRs; it found no matching
PS5 export changes for these internal names and warns that it does not inspect
internal functions or instruction opcodes.

### Fourth targeted artifact and export compatibility

The attached `RecompileX_4_artifacts.zip` passed ZIP integrity validation. Its
`ios-build-manifest.json` source revision is
`1665abf6010f38176fbd21bbae5ad5d65d267c79`. The extracted PRX is 17,629,784
bytes with SHA-256
`24d11faed292fe8e72ce299972f1e0ce9be946fa7e887958ad5081b7392f55ba`. The
manifest hash, size, exports, dependencies and Mach-O metadata match direct
inspection: arm64 iPhoneOS, minimum OS 18.0, SDK 26.5,
`@rpath/libSceAgcDriver.prx`, 7,289 dynamic exports and 21 dependencies.

Direct export-trie comparison with the third artifact found zero removals and
exactly two additions: `_9M1E1rWbprA` maps through the repository NID algorithm
and the retained Mach-O symbol string to
`AgcDriver::DriverDetail::RetargetPs5DriverMemory(unsigned long long)`;
`_B5UaduP2azc` maps to
`AgcDriver::DriverDetail::DriverMemoryBase()`. The source signatures and
demangled names agree. The other 7,287 exports remain unchanged. Architecture,
platform, deployment target, SDK, install name and all 21 dependencies also
match. These are helper APIs introduced by the relocation implementation; no
existing exported function signature changed in this revision.

The user's full-library source revision
`abb1ee929055b745966af8a4d634b5a0ea01b092` is an ancestor of the fourth
artifact. Its source delta contains 26 paths, all inside the existing targeted
allowlist, with no third-party submodule changes. A real-PRX replacement
integration using the third and fourth artifacts and their manifests passed;
it retained every baseline export and kept `Game.dylib`, RxPlayer, runtime,
MoltenVK and the unrelated PRX byte-identical.

The original unsigned IPA is not mounted in this development environment, so
its export set has not been directly compared here. The WSL diagnostic below
extracts its actual AGC binary and compares authoritative export-trie results
with the fourth artifact before the normal baseline and replacement checks.
The replacement utility now permits only these two added NIDs. It continues to
reject removals/renames, any other added export, metadata/dependency changes,
manifest/hash mismatch, invalid provenance and archive integrity failures. The
synthetic end-to-end fixture proves acceptance of both allowed additions and
rejection of removed, renamed and unrelated added symbols plus incompatible
architecture, platform, minimum OS, SDK, install name and dependency data.
The replacement preserves `Game.dylib` and all unrelated IPA members byte for
byte. No artifact binary or ZIP is committed.

Validation passed with `python3 tools/ios/tests/test_macho_inspect.py
/tmp/recompilex4-libSceAgcDriver.prx`,
`python3 tools/ios/tests/test_replace_ios_library_in_ipa.py`,
`python3 tools/ios/tests/test_manifest_generation.py
/tmp/recompilex4-libSceAgcDriver.prx`,
`python3 tools/ios/tests/test_submodule_status.py`,
`python3 tools/check_conventions.py`, `python3 tools/debt_fold.py --check` and
`git diff --check`. The actual IPA file remains on the user's WSL filesystem;
only comparison and physical validation of that file remain.

### WSL libc replacement for the fifth AGC IPA

The user reported the following WSL paths. These commands preserve the fifth
AGC IPA and both artifacts, extract the libc PRX and manifest from the
successful library-only artifact, verify the PRX against that artifact's own
hash, generate a baseline that validates the embedded AGC exports/history,
replace only libc, and package the new unsigned IPA separately:

```bash
cd "$HOME/RecompileX"
CONVERTED="${CONVERTED_DIR:?set CONVERTED_DIR to the local converted-games directory}"
IPA="$CONVERTED/PPSA02929-agc-vulkan-e7c4084fd565.ipa"
ARTIFACT="${ARTIFACT_ZIP:?set ARTIFACT_ZIP to the local artifact archive}"
MANIFEST="$CONVERTED/RecompileX_1-libc-manifest.json"
PRX="$CONVERTED/RecompileX_1-libc.prx"
BASE_COMMIT=abb1ee929055b745966af8a4d634b5a0ea01b092

unzip -t "$ARTIFACT"
unzip -p "$ARTIFACT" ios-build-manifest.json > "$MANIFEST"
unzip -p "$ARTIFACT" build-ios-libc-targeted/core/libs/libs/libc.prx > "$PRX"
python3 - "$MANIFEST" "$PRX" <<'PY'
import hashlib
import json
import pathlib
import sys

manifest = json.loads(pathlib.Path(sys.argv[1]).read_text(encoding="utf-8"))
entries = [entry for entry in manifest["libraries"] if entry["name"] == "libc.prx"]
if manifest["build_mode"] != "libc" or len(entries) != 1:
    raise SystemExit("the library artifact manifest must describe exactly one targeted libc PRX")
prx = pathlib.Path(sys.argv[2]).read_bytes()
digest = hashlib.sha256(prx).hexdigest()
if digest != entries[0]["sha256"] or len(prx) != entries[0]["size"]:
    raise SystemExit("extracted libc PRX does not match this artifact's manifest hash and size")
print(f"Verified libc.prx: sha256={digest}")
PY

TARGET_SHORT=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["source_commit"][:12])' "$MANIFEST")
BASELINE="$CONVERTED/PPSA02929-libc-baseline-${TARGET_SHORT}.json"
OUTPUT="$CONVERTED/PPSA02929-agc-vulkan-libc-${TARGET_SHORT}.ipa"
test -f "$IPA"
test ! -e "$OUTPUT"
python3 tools/ios/create-ipa-library-baseline.py \
  --ipa "$IPA" \
  --source-commit "$BASE_COMMIT" \
  --target-manifest "$MANIFEST" \
  --library libc \
  --output "$BASELINE"
python3 - "$IPA" "$BASELINE" <<'PY'
import hashlib
import json
import pathlib
import sys
import zipfile

sys.path.insert(0, str(pathlib.Path("tools/ios").resolve()))
from macho_inspect import inspect

ipa_path, baseline_path = map(pathlib.Path, sys.argv[1:])
with zipfile.ZipFile(ipa_path) as archive:
    manifest_path = next(name for name in archive.namelist() if name.endswith("/RecompileXBuildManifest.json"))
    ipa_manifest = json.loads(archive.read(manifest_path))
    agc_path = next(name for name in archive.namelist() if name.endswith("/Frameworks/libSceAgcDriver.prx"))
    agc_bytes = archive.read(agc_path)
baseline = json.loads(baseline_path.read_text(encoding="utf-8"))
actual_exports = inspect(agc_bytes)[0]["exports"]
recorded_exports = next(entry["exports"] for entry in ipa_manifest["libraries"] if entry["name"] == "libSceAgcDriver.prx")
actual_hash = hashlib.sha256(agc_bytes).hexdigest()
authorized = {"_9M1E1rWbprA", "_B5UaduP2azc"}
if actual_hash != "bda2c7177fa13a87567d07a35fe24daac853fe3e0c1f3ac77740278d301fc454":
    raise SystemExit("IPA AGC binary does not match the pinned historical recovery artifact")
if len(recorded_exports) != 7287 or len(actual_exports) != 7289 or set(actual_exports) - set(recorded_exports) != authorized or set(recorded_exports) - set(actual_exports):
    raise SystemExit("IPA AGC export difference is not exactly the reviewed 7,287-to-7,289 additive change")
latest_agc = next(record for record in reversed(ipa_manifest["replacements"]) if record["name"] == "libSceAgcDriver.prx")
recovery, = baseline["export_recoveries"]
baseline_agc = next(entry for entry in baseline["libraries"] if entry["name"] == "libSceAgcDriver.prx")
if latest_agc["sha256"] != actual_hash or recovery["sha256"] != actual_hash or recovery["source_commit"] != latest_agc["source_commit"] or recovery["added_exports"] != sorted(authorized) or baseline_agc["exports"] != actual_exports:
    raise SystemExit("generated baseline does not contain the verified full AGC export set and provenance")
print(f"Verified historical AGC recovery: sha256={actual_hash}, exports={len(actual_exports)}")
PY
python3 tools/ios/replace-ios-library-in-ipa.py \
  --ipa "$IPA" \
  --base-manifest "$BASELINE" \
  --target-manifest "$MANIFEST" \
  --library libc \
  --replacement "$PRX" \
  --output "$OUTPUT"
bash tools/ios/package-unsigned-ipa.sh "$OUTPUT"
```

The user reports that this sequence passed artifact ZIP integrity and
extracted libc binary hash/size checks, inspected all 414 bundled PRX files,
and recovered the actual fifth IPA's AGC metadata to the verified 7,289-export
list. The libc replacement initially stopped at four additional locale bridge
exports; the narrowly reviewed compatibility rule for exactly those four is
implemented and covered by regression tests. The Cloud workspace does not
mount the user's converted-games directory, so the actual replacement execution remains a WSL task.
The later physical gameplay report confirms interactive scenes, but does not
identify the exact libc artifact revision used. Do not infer artifact
provenance beyond the user's report.

To rerun only the locally blocked replacement after updating the WSL checkout,
reuse the previously verified baseline, manifest and extracted libc PRX:

```bash
cd "$HOME/RecompileX"
git pull --ff-only origin main
CONVERTED="${CONVERTED_DIR:?set CONVERTED_DIR to the local converted-games directory}"
IPA="$CONVERTED/PPSA02929-agc-vulkan-e7c4084fd565.ipa"
MANIFEST="$CONVERTED/RecompileX_1-libc-manifest.json"
PRX="$CONVERTED/RecompileX_1-libc.prx"
TARGET_SHORT=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["source_commit"][:12])' "$MANIFEST")
BASELINE="$CONVERTED/PPSA02929-libc-baseline-${TARGET_SHORT}.json"
OUTPUT="$CONVERTED/PPSA02929-agc-vulkan-libc-${TARGET_SHORT}.ipa"
test -f "$IPA" && test -f "$BASELINE" && test -f "$MANIFEST" && test -f "$PRX"
test ! -e "$OUTPUT"
python3 tools/ios/replace-ios-library-in-ipa.py \
  --ipa "$IPA" \
  --base-manifest "$BASELINE" \
  --target-manifest "$MANIFEST" \
  --library libc \
  --replacement "$PRX" \
  --output "$OUTPUT"
bash tools/ios/package-unsigned-ipa.sh "$OUTPUT"
```

### Earlier WSL Dreaming Sarah AGC replacement commands

The user supplied the WSL paths and the original IPA's full-library source
revision `abb1ee929055b745966af8a4d634b5a0ea01b092`. That commit exists in the
repository history. This workspace does not mount the user's converted-games directory, so
the following commands are recorded for the user's WSL checkout. They preserve
the original IPA and verify the PRX against the fourth artifact's own
manifest; they do not use a hash from an earlier build.

```bash
cd "$HOME/RecompileX"
CONVERTED="${CONVERTED_DIR:?set CONVERTED_DIR to the local converted-games directory}"
IPA="$CONVERTED/PPSA02929.ipa"
ARTIFACT="$CONVERTED/RecompileX_4_artifacts.zip"
MANIFEST="$CONVERTED/agc-relocation-1665abf6010f.json"
PRX="$CONVERTED/libSceAgcDriver-1665abf6010f.prx"

unzip -t "$ARTIFACT"
unzip -p "$ARTIFACT" ios-build-manifest.json > "$MANIFEST"
unzip -p "$ARTIFACT" build-ios-agc-targeted/core/libs/libs/libSceAgcDriver.prx > "$PRX"
python3 - "$MANIFEST" "$PRX" <<'PY'
import hashlib
import json
import pathlib
import sys

manifest = json.loads(pathlib.Path(sys.argv[1]).read_text(encoding="utf-8"))
entry = [item for item in manifest["libraries"] if item["name"] == "libSceAgcDriver.prx"]
if len(entry) != 1:
    raise SystemExit("target manifest must contain exactly one libSceAgcDriver.prx")
replacement = pathlib.Path(sys.argv[2]).read_bytes()
actual = hashlib.sha256(replacement).hexdigest()
if actual != entry[0]["sha256"] or len(replacement) != entry[0]["size"]:
    raise SystemExit("extracted PRX hash does not match this artifact's manifest")
print(f"Verified {entry[0]['name']}: sha256={actual}")
PY

python3 - "$IPA" "$PRX" <<'PY'
import re
import sys
import zipfile
from pathlib import Path
from tools.ios.macho_inspect import inspect

with zipfile.ZipFile(sys.argv[1]) as archive:
    paths = [item.filename for item in archive.infolist() if re.fullmatch(r"Payload/[^/]+\.app/Frameworks/libSceAgcDriver\.prx", item.filename)]
    if len(paths) != 1:
        raise SystemExit("the original IPA must contain exactly one libSceAgcDriver.prx")
    baseline_bytes = archive.read(paths[0])
target_bytes = Path(sys.argv[2]).read_bytes()
baseline_slices = inspect(baseline_bytes)
target_slices = inspect(target_bytes)
if len(baseline_slices) != 1 or len(target_slices) != 1:
    raise SystemExit("both AGC binaries must be thin Mach-O slices")
baseline, target = baseline_slices[0], target_slices[0]
for field in ("architecture", "platform", "minimum_os", "sdk_version", "install_name", "dependencies"):
    if baseline[field] != target[field]:
        raise SystemExit(f"AGC metadata mismatch in {field}: {baseline[field]} vs {target[field]}")
removed = sorted(set(baseline["exports"]) - set(target["exports"]))
added = sorted(set(target["exports"]) - set(baseline["exports"]))
known = {
    "_9M1E1rWbprA": "AgcDriver::DriverDetail::RetargetPs5DriverMemory(unsigned long long)",
    "_B5UaduP2azc": "AgcDriver::DriverDetail::DriverMemoryBase()",
}
print("added exports:", [(name, known.get(name, "unrecognized")) for name in added])
print("removed exports:", removed)
if removed or set(added) - set(known):
    raise SystemExit("the IPA export delta is not compatible with the approved AGC relocation additions")
print(f"verified {len(baseline['exports'])} baseline exports retained; target has {len(target['exports'])} exports")
PY

TARGET_SHORT=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["source_commit"][:12])' "$MANIFEST")
BASELINE="$CONVERTED/PPSA02929-agc-baseline-${TARGET_SHORT}.json"
OUTPUT="$CONVERTED/PPSA02929-agc-relocated-${TARGET_SHORT}.ipa"
test -f "$IPA"
test ! -e "$OUTPUT"
python3 tools/ios/create-ipa-library-baseline.py \
  --ipa "$IPA" \
  --source-commit abb1ee929055b745966af8a4d634b5a0ea01b092 \
  --target-manifest "$MANIFEST" \
  --output "$BASELINE"
python3 tools/ios/replace-ios-library-in-ipa.py \
  --ipa "$IPA" \
  --base-manifest "$BASELINE" \
  --target-manifest "$MANIFEST" \
  --replacement "$PRX" \
  --output "$OUTPUT"
bash tools/ios/package-unsigned-ipa.sh "$OUTPUT"
```

The source revision comes from the user's supplied build record; the baseline
utility still verifies ancestry and unchanged recursive submodules. The
replacement is a new path, leaving `PPSA02929.ipa` untouched. Verify the
packaged output in LiveContainer and retain only the updated PRX plus its
manifest record; `Game.dylib` and every unrelated IPA member remain unchanged.

### Targeted AGC library build and IPA replacement

Codemagic now exposes **RecompileX AGC iOS library** as a separate dashboard
workflow. It uses the existing manual trusted-main preflight, M2 and Xcode
26.6. `tools/ios/build-codemagic-libraries.sh` accepts only `all` or
`libSceAgcDriver`; the targeted selection uses a dedicated fresh
`build-ios-agc-targeted` tree, configures a clean iPhoneOS arm64 build, then asks CMake for
`libs_libSceAgcDriver`. CMake resolves that PRX's declared dependencies,
including AGC shader generation, SDL2, PNG/JPEG/Zstd, runtime and NID patching.
The targeted path still rebuilds host tools on each worker because Codemagic
does not cache the CMake tree or host-tool directory. It skips the unrelated
FFmpeg download/build only when both the iOS target and
`ANYPS5_TARGETED_LIBRARY=libSceAgcDriver` are selected. The full workflow
continues to build FFmpeg, all libraries, the runtime and player as fallback.
The targeted workflow publishes only the changed PRX, manifest and build
diagnostics; it does not package or upload a player or game IPA.

The targeted worker does not rely on a cached `build-ios` tree. It receives
the existing architecture/Xcode-specific ccache path; host tools are rebuilt,
and FFmpeg is unnecessary for the AGC library's dependency graph. On a cold
cache it still has to install CMake/Ninja, clone submodules, build host tools
and the AGC PRX dependency graph. No build-duration guarantee is claimed.

`tools/ios/write-ios-library-manifest.py` writes commit and recursive
submodule provenance, SDK/deployment configuration, hashes, architectures,
install names, dependencies and exported symbols. Full Codemagic builds now
publish that manifest and include it in `RxPlayer.app`; conversion retains it
inside a generated title IPA. `tools/ios/replace-ios-library-in-ipa.py`
requires a baseline manifest tied to the original IPA and targeted manifest. It
checks source ancestry, matching recursive submodule revisions, IPA PRX hash,
arm64/iPhoneOS platform, deployment target, exports, dependencies and install
name. It requires all baseline exports to remain and allows only
`_9M1E1rWbprA` and `_B5UaduP2azc` as additional exports before replacing only
`Frameworks/libSceAgcDriver.prx`. It updates the
embedded manifest to record the replacement, validates ZIP integrity and
confirms every other member—including `Game.dylib`, RxPlayer, runtime and
unchanged PRXs—remains byte-identical. The resulting unsigned IPA can be
wrapped with `tools/ios/package-unsigned-ipa.sh` for iPhone downloads.
The replacement utility rejects an IPA that already contains a provisioning
profile or app code-signature directory; LiveContainer should sign the
resulting unsigned package after import.

The old Dreaming Sarah IPA and its producing Codemagic artifact are not in this
workspace. If that legacy IPA lacks the embedded manifest,
`tools/ios/create-ipa-library-baseline.py` inspects its PRX binaries and makes a
baseline using the source SHA recorded in the Codemagic build record. It also
requires no third-party submodule changes and only AGC/build/docs changes
between base and target. The SHA is operator-supplied because the historical
IPA has no cryptographic source-revision record; the generated manifest states
this limitation. If the build record or exact IPA baseline cannot be matched,
do not use the targeted package; run the full workflow and regenerate the
title IPA instead.

Synthetic end-to-end replacement tests pass for the two approved added
exports, rejection of removals, renames and unrelated additions, incompatible
binary metadata, exact replacement bytes, unchanged game/player/runtime/library
members, embedded provenance updates, and ZIP integrity. Both Python test entry
points pass. The actual fourth PRX also passed export-trie, stripped-binary,
manifest-hash and Mach-O metadata checks. Direct comparison with the third
artifact confirms 7,287 unchanged exports, the two known additions, 21
unchanged dependencies and identical platform/SDK/install-name metadata. The
original Dreaming Sarah IPA is not mounted in this workspace. The user reports
that it was successfully repackaged with the fourth PRX, installed and
physically tested; the device diagnostics validate the AGC relocation. The
fourth artifact was user-built through Codemagic; no remote build was started
in this session.
The targeted workflow, manifest tools and IPA replacement utilities were
fast-forward published as `1fa8ab6f115490467d95480d54724271ef57e594`
(`feat(ios): add targeted AGC rebuild workflow [skip ci]`). GitHub reported no
Actions runs for that push.

### P0 ARM64 va_list formatting crash

The crash stack reaches the explicit guest `vsnprintf_nid_postfix` API. The
guest `VaList` in `SceTypes.hpp` is the packed 24-byte x86-64 System V record:
`gp_offset`, `fp_offset`, `overflow_arg_area` and `reg_save_area`. Apple ARM64
uses a different native `std::va_list` representation. Before this change the
non-Windows explicit `vsnprintf` path cast the guest record to
`std::va_list*`, then called `std::vsnprintf`; that mismatched interpretation
accounts for the invalid host read at the reported address.

The explicit guest `vasprintf`, `vfprintf`, `vprintf`, `vsprintf`, `vsnprintf`
and `vfscanf` paths now use the existing guest-aware `FormatWindows` parser or
`FormatArguments` scanner. `vfscanf` retains `FileStream` open, mode, status and
directory-read-error handling while using the guest argument reader for both
narrow and wide conversions. Bounded formatting translates formatter size
overflow to `-1` and `EOVERFLOW`.

The new regression test builds a synthetic PS5 `VaList` directly, without
copying a host `va_list`. It covers integer, string and pointer arguments,
floating-point values, dynamic width and precision, exhaustion of the five
available general-register argument slots and overflow stack arguments, mixed
types, and the guarantee that the
input guest record is not mutated. Native variadic wrappers remain separate
from the explicit guest `VaList` entry points. Their host lists are only
converted by `GuestVaListFromHost` on x86-64 and Windows; on Apple ARM64 that
helper rejects conversion instead of reading one ABI as another. Some native
wrappers that need guest-only format extensions therefore remain unsupported
on Apple ARM64.

The audit found no other direct `reinterpret_cast<std::va_list*>` of an
explicit guest record in the local libc source. The guarded host-to-guest
helper is also used by native variadic wrappers in `Formatting.cpp`,
`FormattingWide.cpp`, `ScanningWide.cpp`, `AllocatingStrings.cpp`, `Syslog.cpp`
and `Errors.cpp`; these paths were not changed to reinterpret guest data as
native data. Upstream PR #19434 is a separate integration risk: its proposed
`vsnprintf`/`vsprintf` forwarders cast a native variadic list to `VaList*`.
Do not integrate those wrappers unchanged on Apple ARM64.

This patch addresses the crash path identified in the device trace. It does
not establish that every Apple native variadic wrapper supports guest-only
format extensions, nor has it been rebuilt for iOS or retested on the phone.

### Upstream review

Compared the fork at `1b5f933486` with `boykopovar/AnyPS5` at `84f71009d2`
from merge base `c8c96b4f74` (39 fork-only and 1,635 upstream-only commits).
The pre-change export overlap scan covered 1,022 upstream PRs and zero fork
PRs. Upstream #18112 and #18190 mirror exports and #28301 concerns named
mapping slots. The fork branch check reported no overlap. The optional
whole-fork comparison against upstream could not resolve 290 PR comparisons.
Review of all 31 flagged patches touching these memory files found two
changes to `DoMapDirect`. #24034 rechecks fixed target pins and #28264
validates mapper targets. Neither changes the Apple reservation split.
No upstream merge, rebase or PR was performed.

| Area | Findings and relevance |
| --- | --- |
| Guest reservations | `ba6ed5ed0c` validates the requested alignment separately from page alignment for fixed reservations. `59dc445eaa` tests protection and advice boundaries. Check these cases inside the reduced Apple arena from fork commit `6dc2d2a6c1`. |
| Apple memory tests | `93d9baef14` checks that unmapping keeps a page reserved. `2d46994a99` inspects host permissions after fixed remapping. `326fe5162d` checks guest thread stack placement. These macOS checks are candidates for device validation. |
| Platform limits | `0c8c74bee6` caches a direct-memory mapping under `__linux__`. The upstream GuestArena changes address Windows mappings. Neither resolves the iPhone address-space limit. |
| Mach-O | `ef3333b966` lets import auditing tolerate missing weak dependencies. Required imports still need resolution. An isolated upstream regression test failed on the fork and passed with the upstream audit tool. The upstream delta contains no changes under `tools/ios` or `core/recompiler`. |
| Recompilation | `fc37faebf0` allocates instruction bitmaps lazily, `4781cfa406` checks executable ranges and `4c1ed9c6f7` batches call-site resolution. Evaluate peak memory and translation equivalence before adapting these relinker ideas to `rx`. |

## Architectural decisions and rationale

On an early Apple reservation limit, split the pages actually reserved,
keeping the lower half rounded up to a page and returning the upper half to
the host. Split host ranges around the system interval so the occupied ranges
stay disjoint. For non-fixed direct maps, translate placement ENOMEM into
`SCE_KERNEL_ERROR_ENOMEM` without changing the caller's pointer. Fixed
mappings and unrelated exceptions keep their prior handling. A returned error
alone would still leave the game without the requested mapping.

Explicit guest `v*` formatting and scanning APIs consume the guest's packed
SysV `VaList` through the guest-aware parser. Native variadic wrappers remain
separate; the host-to-guest conversion helper remains guarded to x86-64 and
Windows rather than interpreting Apple ARM64 storage as SysV.

Retain the [C++ backend](RECOMPILER.md) as the reference for guest registers,
stack effects and library bridges. The [existing iOS path](IOS.md) converts on
a host and loads a packaged library through `RxPlayer`. A local compiler on the
phone must also satisfy the device's signing and loading requirements.

Compare an LLVM IR emitter and direct ARM64 generation against that reference.
LLVM can handle register allocation and object generation. A direct emitter could
reduce tool dependencies but must implement instruction selection, relocations
and ABI handling. Measure memory, time and correctness before selecting a backend.

Keep GitHub as the source of truth and preserve existing GitHub-hosted workflows and security hardening. Codemagic is a separate provider with its own manual workflows and does not add a GitHub runner label. Restrict provider builds to the current trusted `main` revision, install required tools explicitly, and keep provider configuration separate from GitHub Actions choices.

Keep the existing unsigned IPA package and artifact upload steps. Build tools run natively for the selected host architecture, while CMake and Xcode target iOS ARM64 at deployment target 18.0. Do not assume a provider image includes Homebrew, CMake, Ninja or the other tools expected by the build scripts.

Codemagic is the current third-party build provider and is configured for manual M2 builds. Bitrise support findings make it a promising future option, but no pool or workflow integration is authorized. WarpBuild does not support personal accounts and is discontinued.

## Local validation and test results

### RxProbe signature and launch changes

- The pre-change overlap check searched 1,028 upstream and zero fork PRs.
  The names scan covers PS5 exports only. No guest exports were changed.
- Release host CMake and CTest `probe_signature` passed. The 42 fixture
  matched the prior image byte for byte. Fourteen mutations were rejected.
  The diagnostic MOVZ/RET check covered 0, 1, 42, 32767, 32768, 65535 and three
  invalid samples. It only interprets two generated instructions as data. A
  separate ASan/UBSan harness rejected all 2,000 truncations and
  bit flips. LeakSanitizer needed a rerun outside the ptrace sandbox.
  Relinker tests `macos_output` and `macos_code_signature` passed.
- Reproduce with `cmake -S tools/ios/probe -B build-probe`,
  `cmake --build build-probe` and `ctest --test-dir build-probe -V` on Linux.
  For thin ARM64 SHA-256 reference slices run
  `python3 tools/ios/probe/test_probe.py --reference <path>`.
- Clang/LLD cross-compiled the control and LLVM verified its ARM64 export
  and return of 42 by disassembly. Clang syntax checked Main.mm against
  temporary UIKit declarations. Xcode compilation, signing, packaging,
  launch and native execution of the new build remain unverified.
  Shell syntax, workflow trigger inspection and the fork convention check
  passed. The upstream comparison retains the ten findings below.
  No CI or provider build was started.

### GitHub Actions security audit and provider priority

- The earlier Bitrise documentation audit left per-job isolation and teardown unresolved. Support has since confirmed single-job ephemeral VMs, full VM destruction, repository-scoped runners and Xcode 26.6. Its shared cache does not enforce GitHub branch scoping. The user considers Bitrise promising, but it remains inactive pending separate instructions; do not activate a pool.
- WarpBuild is discontinued because the user reports it does not support personal GitHub accounts. Codemagic is now the primary alternative build provider. The user reports that the personal account is connected to RecompileX and Test_Madeira-PATCHED.
- The workflow audit found four privileged `pull_request_target` maintenance workflows, two `workflow_run` workflows, eight `pull_request` workflows, and no `issue_comment`, reusable workflow or repository-dispatch trigger. The privileged workflows operate on trusted base code/API data; the progress commenter publishes an identity-checked untrusted Markdown artifact without executing it. See the audit findings above for the full inventory and residual risks.
- All workflow action refs are pinned to full commit SHAs; all `actions/checkout` steps disable credential persistence. iOS library and RxProbe jobs remain manual, retain existing GitHub-hosted runner inputs/defaults and artifacts, and now require the selected ref to be `main`. No Bitrise label is exposed. No app source code changed.
- Local checks parsed all 29 workflow files and verified every action ref is a full 40-character SHA, all checkout steps use `persist-credentials: false`, the iOS workflows retain only `workflow_dispatch`, all four runner choices/default and artifact settings, and no Bitrise labels or non-GitHub runners were introduced into those workflows. See the final validation section for complete command results.
- GitHub API metadata reports that `main` has no branch protection and the repository has no ruleset. The API could not verify the selected Actions settings. The user must protect `main` and `.github/workflows/**`, confirm the GitHub App's repo-only scope and settings, and obtain Bitrise confirmation of runner isolation and teardown before runner activation. Keep Bitrise disabled if a suitable workflow restriction cannot be established for a public personal repository.
- No workflow was dispatched, no runner activated, no service purchased, and no game data uploaded.

### Codemagic workflow validation

- PyYAML parsed `codemagic.yaml`; local structural checks confirmed exactly two independent workflows, `mac_mini_m2`, Xcode 26.6, ARM64/iOS 18.0, 30/120-minute limits, no `triggering` or `publishing` sections, scoped cache paths, and expected downloadable artifacts.
- `bash -n` passed for both new Codemagic scripts and the shared iOS build scripts. The provider preflight rejected a synthetic webhook source before any network or build operation. The positive path requires the remote public `main` commit and Apple Silicon/Xcode 26.6, unavailable in this Linux workspace.
- Official Codemagic docs were checked at docs repository revision `bd22d4a4d822de49181278a8ac799f2b3bedd6ee`: root YAML workflow format and manual dashboard build procedure; `mac_mini_m2`; stable Xcode 26.6 image (build 17F113, iOS 26.5); 120-minute maximum; and, at that time, 500 free M2 minutes per month for personal accounts. The user later reports a 250-minute allowance; the lower figure is the active planning budget. The prior docs specify reset on the first of each month and no free minutes on Team accounts. The versioned Xcode image lists M2 8-core/12-GB; the general pricing page says 8 GB, so the build is capped at three concurrent compile jobs.
- `python3 tools/check_conventions.py --base origin/main` passed. The required default `python3 tools/check_conventions.py` reports the ten separately documented pre-existing upstream convention errors; it found no new error, so no unrelated cleanup was made.
- The official schema documentation links `https://codemagic.io/codemagic-schema.json`, but this environment's proxy rejected the schema download. The docs repository does not contain the schema. Local YAML/contract checks passed; Codemagic's dashboard YAML editor performs the documented frontend schema validation after publication. The schema excludes max duration, software-version availability and billing entitlement checks.
- The initial configuration checks were local. The user later confirmed the Codemagic ZIP and standalone installation.

### Guest formatting and scanning

- Rebuilt `guest_formatting_tests`, `guest_stdio_variadic_tests`,
  `guest_wide_formatting_tests`, `guest_wide_stream_scan_tests` and
  `guest_scan_count_tests` in `/workspace/rx-full`. Six focused CTests passed:
  `guest_formatting`, `guest_sprintf_s_constraints`, `guest_stdio_variadic`,
  `guest_wide_formatting`, `guest_wide_stream_scan` and `guest_scan_count`.
- The guest allocating strings target rebuilt, but its CTest stops before the
  formatting case: the sandbox denies `process_vm_writev` with `EPERM`. A prior
  retry outside the sandbox returned `ENOSYS`. This environment limitation is
  separate from the formatter changes.
- `python3 tools/check_conventions.py --base origin/main` passed. The required
  default comparison still reports only the ten separately recorded
  pre-existing upstream convention errors.
- `python3 tools/pr_overlap.py --names vsnprintf_nid_postfix
  vfprintf_nid_postfix vasprintf_nid_postfix vprintf_nid_postfix
  vsprintf_nid_postfix vfscanf_nid_postfix` searched 1,013 open upstream PRs.
  It found the `vsnprintf`/`vsprintf` export forwarders in PR #19434; the
  native-list casts in that proposal are unsafe on Apple ARM64 as described
  above. No other matching export proposals were reported.
- `git diff --check` passed. No CI workflow was dispatched and no game files
  were uploaded.

### Guest memory

- A local Linux harness ran both versions of the Apple allocator with simulated
  Mach calls. It assumed a guard from 8 to 393 GiB, a 512 GiB host ceiling and
  a synthetic 4 MiB request aligned to 64 KiB. The old 260 GiB cutoff returned
  all 119 GiB and reproduced the exception. The revised 452.5 GiB cutoff kept
  59.5 GiB and placed the request at 393 GiB. A sealed hint also succeeded.
- All eight selected Release CTests passed in `rx-full`, covering guest
  addresses, direct memory for app, low memory, guest memory, maps scanning,
  fixed anonymous mappings, fixed reservations and executable mappings.
  New tests cover sparse reservations and page rounding. Two gaps with
  `0x7fc000` free bytes and a largest aligned span of `0x3fc000` rejected
  a `0x400000` request with both null and non-null hints. Both preserved
  the output pointer. Freeing one adjacent 16 KiB page allowed the same
  null-hint request to succeed, unmap and release.
- Expanded validation using `tools/select_tests.py targets` in the full
  Release configuration passed 20 of 22 checks including the eight above.
  I stopped the unrelated all-target build during glslang compilation and
  built the selected targets. The full product build remains unverified.
  Both failures reproduced with the previous revision's code.
  - `public_headers` counts both conditional declarations of
    `__truncdfhf2_nid_postfix` at `libSceLibcInternal/include/Api.hpp`
    lines 100 and 102. Auditing an archive of `1b5f933486` gave the same error.
  - `guest_kernel_app_archive_mmap` stopped at `process_vm_readv` with
    EPERM. A retry outside the sandbox returned ENOSYS. Relinking the
    two affected libraries with the baseline arena and direct memory
    sources reproduced EPERM under the sandbox. This test needs a Linux
    host that supports the call.
- These tests exercise virtual placement. The actual device's guard bounds,
  fragmentation and available contiguous space still need measurement.

### Relinker (previous milestone, full suite not rerun for this update)

The Release build completed all 414 steps. The executable reported
`relinker 87801e10fc`. CMake omitted the unsupported optional
`-fzero-init-padding-bits=all` flag. GCC emitted four diagnostics during
compilation. They concern deallocation in `MacOsCodeSignature.cpp`, ignored
attributes in `InputCommandFile.hpp` and possible write overflows in
`Amd64OnlyConverterTests.cpp` and `ControlFlowGraphTests.cpp`. They remain
uninvestigated.

Run `ctest --test-dir /workspace/RecompileX-build-relinker -j2 --output-on-failure`
after activating the build tools. The first run passed 1,265 of 1,270
tests in 318 seconds with zero skips. All 287 tests registered under
`core/relinker` passed, including `macos_output` and `macos_code_signature`.

Two environment-dependent tests passed on retry, bringing the total with
a passing result to 1,267. `nid_database_cache` needed loopback access for
its temporary HTTP server. `frame_capture_minimize_replay` timed out twice
at 20 seconds waiting for process groups to disappear. It passed in 3.88
seconds under a local Linux child subreaper that collects orphaned processes.
The wrapper is `/workspace/RecompileX-build-relinker/ctest_subreaper.py`.

Three tooling tests failed again in isolation from the parallel run.

- `subprocess_encoding` found six calls using locale-dependent decoding in
  `tools/ios/convert_game.py` (81, 104, 120, 126, 136) and `tools/rx_bridges.py` (462).
- `conventions_git_errors` and `tool_script_modes` both expect executable
  mode 100755 for `tools/rx_bridges.py`. Git records 100644.

### Standalone recompiler

The build succeeded with CMake deprecation warnings from Zydis and Zycore.
Doxygen was unnecessary for the test targets. LLVM objcopy fixed the unwind
test after GNU objcopy rejected `--strip-sections`. The prior 8/10 Release
run failed in `rx_bridge` and `rx_bridge_image` on variadic and forwarding
cases. Both crashes reproduced independently. The native reference treated a
host `va_list` as guest storage. Optimized GCC omitted register saves that
reader needed. The reference now consumes arguments with `va_arg` and uses
matching integer widths. Guest implementation and optimization stayed intact.

All 10 Release tests passed in `RecompileX-build-rx`. Both bridge tests
also passed three consecutive reruns each. No evidence links these test
crashes to the player abort.

### Earlier host-generated ARM64 comparison

Run `bash /workspace/RecompileX-probe/run.sh` in this workspace. The input is
a synthetic unsigned 64-bit addition compiled to x86-64 `lea` and `ret`.
`rx` translated both instructions without traps. Four iOS 18 dylibs used the
generated C++ function, its saved LLVM IR, a handwritten IR equivalent and
a handwritten ARM64 equivalent. The last two are single-function prototypes.
The generated C++ and its saved IR produced identical seven-instruction bodies.

LLD applied ad hoc signatures. All four images had 16 KiB-aligned segments and
all nine SHA-256 code slots per image verified. Unicorn executed the ARM64
function from each image. Each matched the native x86-64 sum and expected
guest stack advance on 25 boundary pairs and 1,000 deterministic random pairs.
This exercise used Linux cross-compilation and Unicorn as a host-side validation
tool for synthetic native code. It did not introduce a product emulation path.
Device trust, dyld loading, native execution and fully offline conversion remain
unverified.

### Synthetic on-device experiment

The shared generator emits an ARM64 iOS 18 dylib exporting `_rx_probe`.
It uses the relinker's ad hoc signer. On Linux, `probe_host` generated a
constant 42. LLVM inspected the export and instructions. A separate local
harness exercised 1, 42, 32767, 32768 and 65535. All nine SHA-256 slots
verified per image and Unicorn returned each input. Both `macos_output`
and `macos_code_signature` passed again. GCC repeated the existing signer
warning. This was the host experiment preceding the device report.

On a Mac with Xcode, configure the standalone app from the checkout.

```sh
cmake -S tools/ios/probe -B ../rx-probe-ios -G Xcode \
  -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphoneos \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=18.0
open ../rx-probe-ios/RxProbe.xcodeproj
```

For an Xcode development installation, select the RxProbe scheme, configure
the app and embedded framework for the same team and sign normally. For the
unsigned IPA, the installer must sign nested code as well as the app. Inspect
the installed framework's reported signature before interpreting its result.

### Pre-existing convention errors

`python3 tools/check_conventions.py` compares with `upstream/main`. These ten
findings predate the status file. Locations refer to the tested revision.
The changes passed the comparison against `1b5f933486`. The default check
still exits 1 with the same ten findings against upstream.

| Location | Rule | Finding |
| --- | --- | --- |
| `core/libs/prx/libSceAgcDriver/Execution/src/VulkanDevice.cpp:1662` | env-reference | Missing environment row for `ANYPS5_VULKAN_LIBRARY` |
| `core/libs/prx/libc/include/PortableSse.hpp:16` | extension | `__attribute__` |
| `core/libs/prx/libc/include/PortableSse.hpp:18` | extension | `__attribute__` |
| `core/libs/prx/libc/src/FloatBuiltins.cpp:295` | extension | `#pragma` |
| `core/libs/prx/libc/src/FloatBuiltins.cpp:311` | extension | `#pragma` |
| `core/recompiler/CMakeLists.txt:114` | system-dependency | `find_program(RX_OBJCOPY ...)` |
| `core/recompiler/launcher/Launcher.cpp:5` | extension | `__attribute__` |
| `core/recompiler/tests/Differential.cpp:15` | extension | `__attribute__` |
| `docs/dev/debt/changes/ios-libyuv-neon.md:3` | debt-file | Checker expects `docs/dev/debt/libs.md` |
| `docs/dev/debt/changes/rx-guest-function-pointers.md:3` | debt-file | Checker expects `docs/dev/TechnicalDebt.md` |

## Known issues and outstanding tasks

1. The prior build failed because Clang targeted `arm64-apple-ios18.0-macabi`
   while CMake used `CMAKE_SYSTEM_NAME=iOS` without explicitly setting
   `CMAKE_OSX_SYSROOT`. The main CMake build now receives the absolute
   `xcrun --sdk iphoneos --show-sdk-path` result. FFmpeg's vcpkg triplet also
   receives this path. A new preflight rejects non-iPhoneOS SDK paths and
   checks C, C++, Objective-C, Objective-C++ target triples plus UIKit before
   compilation. A macOS/Xcode run must still verify the real SDK and compile
   commands end to end.
2. The fourth relocation PRX and complete manifest were validated and used to
   replace AGC in the existing IPA; the original IPA was preserved. Its
   physical test confirms relocatable mapping with `overlapHost=0`.
3. The fifth targeted artifact physically validated Vulkan initialization and
   rendered the first frame. The user later confirmed interactive gameplay in
   tested scenes, so the earlier `RetainLocale` abort is historical and the
   first gameplay milestone is complete. The unfolded-launch/portrait
   presentation issue remains separate; full playthrough, save/load, repeated
   launch stability and artifact-specific locale-fix attribution remain open.
4. Investigate duplicate SDL Objective-C class warnings separately, including
   class ownership/linkage and possible effects; they were not implicated by
   the prior MapDriverMemory exception.
5. With interactive gameplay now user-confirmed, continue the staged unsigned
   IPA export, local IPA packaging, native Mach-O linking and full on-device
   recompilation phases recorded above and in DEVELOPMENT_TASKS.md.
6. The three earlier tooling failures and ten convention errors remain
   separate. No unrelated cleanup or GPU changes were made.
7. The Release bridge test crashes were investigated independently. All ten
   Release recompiler tests now pass; the two bridge tests passed three
   consecutive reruns. They are not implicated by the player crash.
8. The hosted macOS runner choices have not been exercised by actual Xcode
   builds. The runner dropdown still defaults to macos-15; user-started
   workflow_dispatch runs are required for end-to-end verification.
9. The user confirmed the RxProbe ZIP worked on iPhone. Five targeted AGC
    builds were user-started; the third exposed the fixed-address conflict,
    the fourth validated relocation, and the fifth rendered the first frame
    and loaded game resources. Vulkan initialization/presentation are
    physically validated. The full Codemagic iOS libraries/player workflow has
    not been tested from this workspace. No build was dispatched here.
10. Bitrise support confirmed single-job ephemeral VMs, full VM destruction,
    repository-scoped runners, Xcode 26.6 and a shared cache without GitHub
    branch scoping. It is promising but inactive; do not implement or activate
    a pool without separate instructions.
   WarpBuild remains discontinued for personal GitHub accounts.

## Pending user decisions and authorizations

- The existing unsigned Dreaming Sarah IPA remains in the user's local converted-games directory, with full-library source revision
  `abb1ee929055b745966af8a4d634b5a0ea01b092`. It is not mounted in this
  workspace; run the documented WSL comparison and replacement there. Physical
  iPhone retest remains user performed; keep game data and raw diagnostics local.
- For a legacy base IPA with no embedded manifest, create a baseline locally
  from the full commit SHA shown in the Codemagic build that produced that
  player's libraries:
  `python3 tools/ios/create-ipa-library-baseline.py --ipa DreamingSarah.ipa --source-commit <full-sha> --target-manifest ios-build-manifest.json --output DreamingSarah-baseline.json`.
  Replace the PRX only after the baseline tool succeeds:
  `python3 tools/ios/replace-ios-library-in-ipa.py --ipa DreamingSarah.ipa --base-manifest DreamingSarah-baseline.json --target-manifest ios-build-manifest.json --replacement libSceAgcDriver.prx --output DreamingSarah-updated.ipa`.
  Wrap the output with `bash tools/ios/package-unsigned-ipa.sh DreamingSarah-updated.ipa`, then import the ZIP into LiveContainer. Keep the IPA, game library, PRX and diagnostics local.
- Routine validated fast-forward pushes to icbto09/RecompileX main are
  authorized. Include [skip ci] and review triggers before each push.
  Preserve published history. CI builds require separate explicit
  authorization.
- Only the user may initiate remote builds. For this P0, test the repacked
  Dreaming Sarah IPA through LiveContainer; compare standalone only after
  native player evidence is collected. Keep raw logs and private paths local.
- Bitrise support findings are recorded above. A future proposal still needs
  review of GitHub workflow protection, app scope and the cache branch-scoping
  limitation. Do not resume integration or activate a pool without separate
  instructions.
- No `CODEOWNERS` file currently exists. Add required review ownership for
  workflow changes along with the `main` protection/ruleset in GitHub settings;
  the Actions settings API was unavailable for independent confirmation.
- WarpBuild investigation is closed. The Codemagic account and repository
  connection are user-reported as complete. Check the account usage and billing
  state in its dashboard before starting builds; no credentials should be sent
  in chat.
- Keep game files, credentials, secrets and private transcripts out of GitHub.

The iPhoneOS SDK correction was published to `main` in
`abb1ee929055b745966af8a4d634b5a0ea01b092`
(`fix(ios): select native iPhoneOS SDK [skip ci]`). No remote build was
started. GitHub Actions workflow execution remains manual-only.
