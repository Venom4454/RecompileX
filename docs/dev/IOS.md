# iOS port (RecompileX)

RecompileX is a fork of AnyPS5 that aims to run PS5 games natively on an iPhone. AnyPS5 already turns a PS5 executable into a native program that links against reimplemented system libraries. On a PC or an Intel Mac the game's code stays x86-64 and runs directly on the CPU. An iPhone has an ARM64 CPU and allows no just-in-time translation without a debugger attached, so the port needs three things:

1. **The system libraries built for iOS ARM64.** This is the first stage and needs no game files.
2. **A static recompiler** that turns the game's x86-64 code into ARM64 when it is converted, and small bridges where recompiled code calls a library, since the two follow different calling conventions (System V x86-64 and AAPCS64). How it works and where it stands: [RECOMPILER](RECOMPILER.md).
3. **An iOS app** that holds the recompiled game and the libraries, with the game's data imported on the device.

## Current PRAGMATA status — entry point reached; gameplay remains very slow

PRAGMATA (PPSA02530) has physically loaded its native library, initialized guest memory and reached the guest entry point through LiveContainer on iOS 27.3. In the latest user-reported test, the opening reached 36.1 FPS, the title screen ran at 3–6 FPS, and gameplay at approximately 0.1–1.5 FPS. Startup/entry-point execution is confirmed; useful gameplay performance is not.

One graphics report interval recorded 19,358 MiB cumulatively reclaimed over 152 GPU completion waits, 4,037 MiB of guest imports, 338 MiB of detached images, 9,982 ms attributed to resource binding in a nominal 10-second interval, and 276 MoltenVK timestamp allocation failures with fallback. The reclaim total is cumulative, not a simultaneous-memory figure. The exact guest-import counter field was not supplied: the source distinguishes current live imported bytes from cumulative bytes ever imported. Detached images remain retained while recorder or in-flight command owners require them.

The latest report after revision `bcfb880e` shows zero working-set completion waits and a peak reported working set of 6,643 MiB. Title-screen performance remains about 2–5 FPS. One interval measured 12,648 MiB of direct storage-image uploads and 12,519 MiB of partial write-backs, while GPU busy/idle time averaged 43.7/208.5 ms per frame. Thirty-eight MoltenVK timestamp-allocation errors remain. These measurements confirm that memory-reclamation waits improved; they do not establish that the image transfers are redundant or that the remaining errors come from failed `vkCreateQueryPool` calls.

The source's `StorageTexture::refresh` proves unchanged images from epochs, write stamps, pending-write state, and original content before skipping work. Changed guest blocks or DCC keys require refresh. Partial write-back preserves pending GPU results for guest-visible ranges. The direct upload/write-back paths can use the GPU with host-imported buffers. No transfer suppression was made without evidence that the guest data can safely remain unchanged.

Draw recipes are only attempted after a draw-cache hit and only apply to eligible direct draws with reusable resources; the current mesh indirect path is outside that recipe. The existing `[recipe] draw` report already exposes pre-check miss reasons and attach/restart counts. The GPU mesh compute shader still consumes a single record, so multi-record GPU processing requires a shader ABI/SPIR-V update and device pipeline-cache invalidation. Approval is needed before that change.

The profiling interval reset now resets `imageResolveUs` together with the other resource-phase values. A host test covers that reset. The zero-wait and frame-rate report remains user-provided; no build or new physical test was run here.

### Current graphics source changes — awaiting player build

Emergency process-memory cleanup no longer drains every reusable pool on each 50 ms emergency poll. It is admitted at most once per second while available process memory is at or below 768 MiB, and rearms only after availability exceeds 1 GiB. With no measured GPU deficit, emergency cleanup requests the existing 64 MiB margin; with a deficit, it requests the measured shortfall plus that margin. The BufferPool targeted overload evicts oldest free, non-slab allocations, at most 64 slots and up to 64 MiB beyond its requested target. A remaining deficit may trigger another bounded callback after required completion; the existing texture-cache fallback remains in place. Active allocations and pool slabs are preserved. A real Vulkan working-set shortage still uses measured shortage handling and can wait for GPU completion when required. The critical idle-trim path uses incremental 64 MiB retention release.

The draw report now separates resource-plan construction from deferred image resolution and table lookups, then reports upload, descriptor updates and other work separately. The 9,982 ms attribution is not treated as pure descriptor-bind cost. The next physical trace should compare these fields to locate actual CPU allocation and image-resolution costs.

The periodic gpu-query-pools report shows application-visible query-pool creates, direct failures and requests deferred by retry backoff, even if timestamp reads did not complete. Timestamp pool capacity and detailed sampling limits are unchanged. MoltenVK can internally fall back after vkCreateQueryPool succeeds, so the retry handler cannot observe that internal path; new counters show application create successes, direct failures and retry-backoff deferrals, but do not prove why a downstream fallback occurred. No shader or shader-cache input changed.

The existing indirect path skips broad completion only when imported argument and count ranges have no pending writer. CPU record reads remain when writes are pending/unresolved or the current mesh-argument ABI cannot safely express multi-record draws. No shader changes were made. Earlier compatible array supersession and descriptor-state correctness changes remain in source. Dreaming Sarah and Mortal Kombat 60 FPS compatibility has not been re-measured.

Focused host WorkingSetRoom tests pass with strict GCC warnings and ASan/UBSan, with LeakSanitizer disabled. A source-fragment harness checks targeted LRU eviction. There has been no full AGC/Vulkan compile, validation-layer run, player build or new physical measurement. StopReport remains enabled. No caches, compiled game libraries or saves were changed.

### Next physical test

Build and test only after independent source review. Keep StopReport enabled. In the same PRAGMATA scene and reporting interval, capture:
- opening/title/gameplay FPS;
- working-set rounds, bytes freed and GPU-wait count;
- memory-trim releases;
- live and ever guest-import counters with their exact labels;
- detached-image bytes plus owners/last-present age;
- resource plan, image resolution, upload and descriptor-work timings;
- timestamp pool create success/failure/deferred counts, dropped ranges and MoltenVK warnings;
- indirect draw path counts and waits.

Do not clear shader caches or replace the converted game library for this measurement. Existing Dreaming Sarah and Mortal Kombat behavior should be checked in their previously tested scenes with StopReport still enabled.

### Player compilation correction

The player build error at source revision a7ef98ef was a Vulkan function pointer wrapper mismatch in CommandState::BindDescriptorSet. cmdBindDescriptorSets is a plain member of DeviceFunctions, not a TrackedFunction; the call uses Context::Resolved. The remaining modified tracked Vulkan calls use members declared as TrackedFunction, while direct descriptor-bind paths use Resolved. This source fix is historical and does not provide Apple/Vulkan validation for the current changes.

### Separate compilation, recovery and packaging reports

The first complete PRAGMATA compilation on revision
`799a2775790c162f12b1b87c0709e74cf144f603` completed 839 jobs over 84,258.5
seconds (about 23 h 24 min), produced 1,298,573,720 bytes of object data and
linked in 1.2 seconds. Its packaging then failed on that build's earlier
library-size restriction. That first run is not the later cache-recovery run.

A subsequent recovery report recorded 838 verified cached objects, one
expected assembly miss and zero uncached C++ source bytes. It reported 51.8 s
for translation, 21.1 s for the recovery compilation stage and 1.2 s for
linking. An intermediate attempt force-closed during linked-output
preservation. The focused correction in revision `405ab803` resolved the
observed preservation failure on a subsequent physical run; its exact
pre-fix cause remains unconfirmed.

The user reports the completed output as a 1,189,381,848-byte `Game.dylib`, a
443,485,195-byte IPA and a 443,485,341-byte LiveContainer ZIP, with successful
packaging taking 32.9 s. The final journal reported `state=completed` and
`detail=CONVERSION COMPLETE`. These figures come from more than one attempt
and must not be combined into a single benchmark. The files and report are not
mounted here, so their artifact hashes and exact build provenance cannot be
independently checked in this workspace.

### Packaging limits and safe recovery

The current application packaging profile permits at most 3 GiB per expanded
IPA member and 3 GiB of aggregate expanded content. ZIP32 records separately
cap an archive/member at 4,294,967,294 bytes; ZIP64 is rejected and the
`0xffffffff` value is reserved. These bounds are not promises about the
maximum size iOS or LiveContainer can load. The base remains an unsigned,
unprovisioned RxPlayer IPA. Game libraries must pass ARM64 iPhoneOS Mach-O,
install-name, export, dependency and deployment checks. An ad-hoc library
signature is allowed because LiveContainer re-signs it.

After linking, the app retains a validated copy under
`Documents/RecompileX-Linked/<attempt>/Game.dylib` with a manifest. If a
package step fails, **4. Package Game** retries using that retained file and
the same base IPA, without recompiling. The physical December 23 package
completed successfully; a separate package-only retry has not yet been
physically tested.

**Pause Conversion** is cooperative: it stops admission of new compiler jobs
and waits for active work to finish. **Resume Conversion** can validate cache
objects after app closure, reboot or compatible updates. Translation and an
unfinished compiler job may need to repeat. Physical pause/reboot recovery
remains pending.

The exact Preview 4 RxProbe IPA, manifest, build log, checksums and embedded
player update are not available in this workspace. Do not infer Xcode, SDK or
minimum deployment version for the public release from the source revision
alone. The only available empty-player candidate is the existing December 19
public RxPlayer artifact, which was not rebuilt for Preview 4 and has not been
independently compared here with the tested app's embedded `PlayerUpdate.zip`.
The release draft records that limitation.

### Local Mac mini preflight for large translation

Run these commands from a clean repository checkout on the user's Mac mini.
They use Xcode's host Clang explicitly, build only host recompiler tests, run a
large-file test plus separate dense-code cases, then run the complete RxProbe
host and strict-warning preflight. All fixtures contain deterministic synthetic
data only. The 220 MiB-file case has 1 MiB of executable bytes and is a
large-file mapping test, not a dense-code workload. Dense 1/4/16/32/64/128/220
MiB executable segments produce much more C++ than input code; run them
separately and check free disk first. The 220 MiB dense case emitted about
2.8 GB of source on this workspace. On macOS the helper samples child RSS with `ps`;
`/usr/bin/time -l` provides the process maximum-resident-set summary.

```bash
cd "$HOME/RecompileX"
test -z "$(git status --porcelain --untracked-files=all)"
git submodule update --init --recursive --depth 1 3rdparty/zydis
export CC="$(xcrun --find clang)"
export CXX="$(xcrun --find clang++)"
export RXPROBE_HOST_CXX="$CXX"
TEST_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/recompilex-large-test.XXXXXX")"

cmake -S core/recompiler -B "$TEST_ROOT/recompiler" -G Ninja -DBUILD_TESTING=ON
cmake --build "$TEST_ROOT/recompiler" --parallel 2
ctest --test-dir "$TEST_ROOT/recompiler" --output-on-failure
/usr/bin/time -l python3 core/recompiler/tests/TranslationStreaming.py \
  "$TEST_ROOT/recompiler/rx" --payload-mib 220 --executable-kib 1024 \
  --functions 4096 --parts 32 --repeat 1 \
  --guest-image-test "$TEST_ROOT/recompiler/rx_guest_image_imports_test"

/usr/bin/time -l python3 core/recompiler/tests/TranslationStreaming.py \
  "$TEST_ROOT/recompiler/rx" --payload-mib 2 --executable-kib 1024 \
  --functions 4096 --parts 8 --repeat 1
/usr/bin/time -l python3 core/recompiler/tests/TranslationStreaming.py \
  "$TEST_ROOT/recompiler/rx" --payload-mib 8 --executable-kib 4096 \
  --functions 4096 --parts 8 --repeat 1
/usr/bin/time -l python3 core/recompiler/tests/TranslationStreaming.py \
  "$TEST_ROOT/recompiler/rx" --payload-mib 8 --executable-kib 4096 \
  --functions 4096 --parts 8 --repeat 2 --varied-functions
/usr/bin/time -l python3 core/recompiler/tests/TranslationStreaming.py \
  "$TEST_ROOT/recompiler/rx" --payload-mib 32 --executable-kib 16384 \
  --functions 8192 --parts 8 --repeat 1

df -h "$TEST_ROOT"
/usr/bin/time -l python3 core/recompiler/tests/TranslationStreaming.py \
  "$TEST_ROOT/recompiler/rx" --payload-mib 64 --executable-kib 32768 \
  --functions 16384 --parts 16 --repeat 1
/usr/bin/time -l python3 core/recompiler/tests/TranslationStreaming.py \
  "$TEST_ROOT/recompiler/rx" --payload-mib 128 --executable-kib 65536 \
  --functions 32768 --parts 32 --repeat 1

df -h "$TEST_ROOT"
/usr/bin/time -l python3 core/recompiler/tests/TranslationStreaming.py \
  "$TEST_ROOT/recompiler/rx" --payload-mib 256 --executable-kib 131072 \
  --functions 65536 --parts 64 --repeat 1

df -h "$TEST_ROOT"
/usr/bin/time -l python3 core/recompiler/tests/TranslationStreaming.py \
  "$TEST_ROOT/recompiler/rx" --payload-mib 440 --executable-kib 225280 \
  --functions 112640 --parts 128 --repeat 1
python3 core/recompiler/tests/GuestImageStreaming.py \
  "$TEST_ROOT/recompiler/rx_guest_image_host" --dense-exec-mib 220

PREFLIGHT_DIR="$TEST_ROOT/rxprobe-preflight"
mkdir -p "$PREFLIGHT_DIR"
bash tools/ios/preflight-rxprobe.sh \
  --stamp "$PREFLIGHT_DIR/host-preflight.json" \
  --build-dir "$PREFLIGHT_DIR/xcode-settings"
```

For the translator sanitizer pass, configure a separate host tree so ordinary
build products remain intact:

```bash
cmake -S core/recompiler -B "$TEST_ROOT/recompiler-sanitized" -G Ninja \
  -DBUILD_TESTING=ON \
  -DCMAKE_CXX_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer -O1 -g' \
  -DCMAKE_EXE_LINKER_FLAGS='-fsanitize=address,undefined'
cmake --build "$TEST_ROOT/recompiler-sanitized" --parallel 2
ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
  ctest --test-dir "$TEST_ROOT/recompiler-sanitized" --output-on-failure
```

If the Mac already has a validated embedded iOS LLVM/Clang/LLD prefix, reuse
it and run the smallest integrated app build after the preflight. This does
not build the runtime library set or LLVM again. Use fresh output/build paths
outside the checkout so provenance still sees a clean source tree:

```bash
export RX_LLVM_IOS_PREFIX="$HOME/Library/Caches/recompilex/llvm-ios/prefix"
test -d "$RX_LLVM_IOS_PREFIX/include" && test -d "$RX_LLVM_IOS_PREFIX/lib"
RXPROBE_HOST_PREFLIGHT_STAMP="$PREFLIGHT_DIR/host-preflight.json" \
RXPROBE_BUILD_DIR="$PREFLIGHT_DIR/integrated-build" \
bash tools/ios/build-rx-probe.sh "$PREFLIGHT_DIR/RxProbe-unsigned.ipa"
```

`build-rx-probe.sh` validates the generated Xcode settings, builds the full
toolchain-enabled `RxProbe` target, checks the ARM64 app/framework and
unsigned bundle, packages the IPA and LiveContainer ZIP, runs artifact and
provenance verification, and leaves diagnostic artifacts on failure. Its
Apple/Xcode portion has not been run in this Linux workspace. If the
LLVM prefix is absent or fails its existing checks, do not silently rebuild it
as part of a routine translator test: first run the pinned-source fetch and
`tools/ios/build-llvm-ios.sh` locally, reusing the configured ccache. The
provider workflow is not needed for host translation tests. Revision
`405ab8039d5a3dbb6d85fa46dbbe037a1bb1ec39` has since been physically tested
for PRAGMATA conversion, packaging, LiveContainer installation and reaching
the guest entry point. The current blocker is runtime branch/bridge
compatibility, not conversion. Do not change runtime or compiler code during
Preview 4 documentation preparation; no build or workflow dispatch is
authorized by this documentation.

Phase A now retains the freshly generated random ARM64 challenge Mach-O and
implements native IPA packaging in `tools/ios/probe/IpaArchive.*`. RxProbe
imports only an unsigned RxProbe template, validates its bundle and ARM64
executable, applies bounded ZIP/path/CRC checks, embeds the generated image and
challenge metadata, writes and verifies an IPA plus a LiveContainer ZIP, then
checks free storage and offers both files and an integrity JSON through the
iOS share sheet. After the
export is installed and signed by LiveContainer, the app automatically loads
the packaged image and calls `_rx_probe`; only a native return matching the
recorded challenge passes. The interpreter remains a data diagnostic and is
not used in this packaged check.

The last user-authorized Codemagic build reached final app linking under Xcode
26.6, iPhoneOS SDK 26.5, ARM64 and iOS 18.0 after Objective-C++ compiled and
`RxReference` linked. It failed because `CGRectGetMidX` and `CGRectGetMidY`
had no CoreGraphics link dependency. The published CMake target links
CoreGraphics explicitly; no retry has occurred. The same link emitted a
duplicate `-lobjc` warning. Since the prior runtime linkage worked, the build
preserves Xcode's default Objective-C runtime setting. The warning is
advisory if linking succeeds.

Before compilation, target-scoped Release settings are checked for both
targets, and their effective SDK versions are compared with
`xcrun --sdk iphoneos --show-sdk-version`. Required frameworks and zlib can be represented in `OTHER_LDFLAGS`
or the RxProbe target's generated Xcode Frameworks build phase. Confirmed
absence from both is fatal; an Apple project representation the local parser
cannot identify is reported as uncertain and remains subject to strict
post-link Mach-O dependency verification. Deployment versions are normalized
(`18.0` and `18.0.0` are equivalent); an unset Objective-C runtime setting
uses Xcode's default with an advisory. Architecture, iPhoneOS SDK, signing,
bundle settings, the RxReference install name and runpath remain required.

The build script creates its configured build directory before CMake opens
the tee log. The portable test checks this from a nonexistent nested path.
This Linux workspace has GCC and system zlib but no AppleClang, CMake, Xcode or
iOS SDK, so Apple compilation, actual generated-project settings, and the
provider's artifact layout remain unverified. One manual RxProbe build is the
smallest platform check, but a paid run is not recommended while the user can
run the full integrated `rxprobe-toolchain-ipa` procedure locally on a Mac
mini. Any provider run still requires fresh independent review and explicit
authorization; the Codemagic workflow's 120-minute setting is a cap, not a
measured duration.

Run the portable archive and probe entry points from the repository root with:

```bash
tools/ios/probe/test-host.sh
```

This is the required Linux/WSL pre-build check as well as the portable test
entry point. It compiles the C++ sources with strict conversion warnings,
checks each shell script separately, compiles Python, exercises synthetic
Mach-O/IPA/provenance/package success and failure cases, and audits the source
CMake/link/package configuration. On macOS, the build script explicitly uses
Xcode's `clang++` for these host tests. After CMake generates the Xcode project,
inspect the effective target before building with:

```bash
python3 tools/ios/probe/preflight.py --root . --build-dir build-rx-probe
```

The `build-rx-probe.sh` workflow runs these checks itself before and after
Xcode. Before compiling, it captures `xcodebuild -showBuildSettings` and checks
the effective RxProbe and RxReference Release values plus dependencies in
either linker flags or the target framework phase. It writes settings and
build logs into `build-rx-probe/`. Confirmed missing dependencies and actual
compile/link failures remain fatal; uncertain Apple project representations
are printed as advisories, and the post-link Mach-O dependency check remains
strict. The duplicate Objective-C warning is advisory. On macOS, check the
captured configuration and build log with:

```bash
python3 tools/ios/probe/preflight.py --root . --build-dir build-rx-probe \
  --build-settings build-rx-probe/rxprobe-build-settings.log \
  --xcode-project build-rx-probe/RxProbe.xcodeproj/project.pbxproj \
  --sdk-version "$(xcrun --sdk iphoneos --show-sdk-version)" \
  --build-log build-rx-probe/rxprobe-xcodebuild.log
```

These local checks do not replace an Xcode link or a LiveContainer device test.

#### Paid-build preflight and local Mac mini workflow

The previous Codemagic host-suite failure was a test expectation: the missing
directory and errno were correctly diagnosed, but the test assumed a temporary
path could not traverse an Apple `/tmp` or `/var` alias. The test now accepts
either observed alias flag and separately exercises exact `yes` and `no`
diagnostics. No security check was relaxed, and this does not confirm the
cause of the earlier iPhone extraction failure.

On Linux/WSL, run the same reusable gate before requesting any Apple build:

```bash
cd "$HOME/RecompileX"
bash tools/ios/preflight-rxprobe.sh
```

It runs `test-host.sh` with the selected host compiler, all Python/package and
native fixtures, strict conversion warnings, shell syntax checks, and the
dedicated PKG suite under ASan/UBSan (LeakSanitizer disabled). Deterministic
synthetic CNT resource generation is exercised by the host regression. This
checks Linux host behavior only; it does not simulate Darwin filesystem
semantics, AppleClang, Xcode or iPhoneOS linking.

At the current revision, the complete host suite passed 310 cases: 298 passed
and 12 existing skips, including 70/70 dedicated PKG tests. GCC conversion-
warning checks passed, and all 70 PKG cases passed ASan/UBSan with
LeakSanitizer disabled. This Linux workspace has no `clang++`, CMake, Xcode or
Apple SDK, so no Apple-specific result is claimed.
Separate ASan/UBSan checks also passed for the rotating diagnostic journal,
guest-image streaming (including a 220 MiB executable segment), and a varied
4 MiB translator fixture, with LeakSanitizer disabled. The guest-image host
harness uses Mach-O assembly on macOS; that Apple-host path has not run here.

### Unified local Mac mini build

The user reports a verified full integrated build at revision
`1ef6d96957bd179e3a3ebc6d475b1315c4e8bcc9` on an Apple Silicon M4 Mac mini
with 16 GB unified memory, Xcode 27.3 build 27C47, iPhoneOS SDK 27.3, and the
existing LLVM 18.1.3 iOS prefix containing 83 ARM64 archives (209 MB), pinned
to `c13b7485b87909fcf739f62cfa382b55407433c0` with cache key
`75f29e98cd19016ac0b807f256a2510003fc7f14daf6721b0e27a9d3d4ccc6eb`. The
report gives 136 GiB available storage. Its unsigned IPA and LiveContainer ZIP
passed archive integrity and SHA-256 verification: IPA
`b202ffbb0c34848a5f38741d0dd8a9dda7ccfcff0f780ec92e50ad6b73b18f7b`; ZIP
`80e4e535bf5d3fd9fd3820c1c23fd9cd94a4ed6a97559122dcb7b43d5142b96c`. Four
Objective-C++ syntax configurations and 70 PKG tests passed. The local driver
does not rebuild LLVM or rebuild that same revision if its saved application,
archives and manifest still pass the full artifact verifier.

Install the small stable home launcher once, from the repository checkout:

```bash
bash "$HOME/RecompileX/tools/ios/install-local-build-launcher.sh"
```

The installer refuses to replace an existing launcher. It writes a revision-
independent wrapper at `$HOME/recompilex-build.sh`; it points to the maintained
`tools/ios/build-local.sh` and does not embed a Git commit hash. The permanent
build command is:

```bash
bash "$HOME/recompilex-build.sh"
```

`player` builds the RecompileX player instead of RxProbe:

```bash
bash "$HOME/recompilex-build.sh" player
```

It takes the same build lock, refuses a changed checkout, fast-forwards `main` and
starts [`build-player-local.sh`](../../tools/ios/build-player-local.sh) of that revision.
That script needs `brew install cmake ninja ccache pkg-config` and builds the host
tools, FFmpeg, MoltenVK, the PRX libraries, the runtime and the player. Everything stays in
`$HOME/Library/Caches/recompilex/player`, so a later build compiles only what changed.
The IPA, its manifest and one log per step go to
`$HOME/RecompileX-Artifacts/player/<revision>`. It runs in the terminal and uploads
nothing. The steps were rehearsed on Linux with stand-ins for Apple's tools; no Mac has
run them yet.

[`build-moltenvk.sh`](../../tools/ios/build-moltenvk.sh) builds MoltenVK from fixed
commits, because the released 1.4.2 has no `VK_EXT_mesh_shader`:

- MoltenVK `b93bdef3`, the head of
  [pull request 2842](https://github.com/KhronosGroup/MoltenVK/pull/2842) by dttdrv,
  which is not merged upstream;
- SPIRV-Cross `6c09849f`, the revision that MoltenVK names, with the fixes of
  [pull request 2686](https://github.com/KhronosGroup/SPIRV-Cross/pull/2686), which is
  merged upstream, and seven later upstream corrections (`cross_corrections` in the script).
  The most important ones keep operations between lanes out of `?:`, `&&` and `||`, where
  Metal runs them only for some of the lanes.

The MoltenVK change splits Metal's 32 KiB of threadgroup memory in fixed halves between
a mesh shader's shared variables and its outputs. The script makes it report the whole
amount for each, because the sum depends on the shader; Metal refuses a pipeline that
needs more in total.
[`trim_shader_cache.py`](../../tools/ios/trim_shader_cache.py) makes MoltenVK drop a failed
shader conversion instead of saving its empty result, compress the Metal source that an older
cache holds as plain text, and compile a stored shader when a pipeline first uses it instead of
compiling all of them while the cache loads.
[`order_passes.py`](../../tools/ios/order_passes.py) changes how passes that share memory stay
in order. MoltenVK declares every addressable buffer as read and written for each pass; now each
pass declares one shared 16-byte buffer. A Vulkan barrier no longer ends a compute pass when a
barrier inside it is enough, one pass instead of four connects a command buffer with the next, and
command buffers are committed under the lock that guards the residency set. The environment
variable `RX_LIST_GPU_BUFFERS` (any value) brings the old way back, and *Faster graphics passes*
in the player's settings sets it when it is off.
[`size_tessellation_buffers.py`](../../tools/ios/size_tessellation_buffers.py) sizes the
temporary buffers of tessellated draws by what the shaders really write; MoltenVK takes
the largest size that Vulkan allows, 512 bytes for each vertex.
[`inline_precise_math.py`](../../tools/ios/inline_precise_math.py) lets Metal inline the additions
and multiplications that must not be merged. SPIRV-Cross wrote each of them as a call of a function
marked `[[clang::optnone]]`. The change follows upstream (`98cbb7c0`, `95fe5ad4`, and `300681bb` for the
sign of zero) and also rewrites the Metal source that an existing cache holds, so nothing has to be
converted again; Metal compiles each shader once more. Two more scripts change SPIRV-Cross:
[`localize_mesh_outputs.py`](../../tools/ios/localize_mesh_outputs.py) keeps mesh outputs in
each thread's own memory, and [`keep_loop_values.py`](../../tools/ios/keep_loop_values.py)
corrects loops that end in more than one block. MoltenVK and SPIRV-Cross are under the
[Apache License 2.0](https://www.apache.org/licenses/LICENSE-2.0).

The launcher initializes Homebrew from `/opt/homebrew/bin/brew` (or `brew` on
PATH), then sources `$HOME/recompilex-env.sh` when that existing optional file
is readable. This preserves any configured compiler-cache path but does not
require the helper. On Darwin it resolves `CC`, `CXX` and `RXPROBE_HOST_CXX`
through `xcrun --find clang` and `clang++`. When the user has no cache override,
the configured path is `$HOME/Library/Caches/recompilex/llvm-ios/ccache` with
a 4 GB size limit; no second ccache is created. The target defaults to ARM64
and iOS 18.0. Only the explicitly authorized LLVM rebuild defaults to four
LLVM jobs; this does not set integrated Xcode concurrency.

It detaches into a new session with `nohup` and `caffeinate -dimsu`, holds an
exclusive kernel `flock` across the worker, and writes a bounded atomic JSON
status for each attempt. The lock is released by the kernel if a process is
terminated, so old PID files and PID reuse cannot keep a stale lock alive.
`status` labels a nonterminal attempt with a free lock as interrupted. A
completed build is successful only after app provenance, ARM64 app state, IPA,
LiveContainer ZIP, hashes, integrity and a freshly generated manifest all
verify. Failure logs and unvalidated candidates remain in their own attempt;
an atomic `latest-successful.json` pointer is changed only after verification.

The worker passes its kernel lock descriptor to build-stage subprocesses, so a
descendant that remains after worker termination continues to hold the lock.
The lock descriptor and attempt ID also survive an in-place handoff when a
fast-forward changes the orchestration script; the new worker verifies the
exact synchronized source revision before proceeding. Process-tree lock tests
run on Linux. Darwin descriptor inheritance and Terminal/Termius disconnect
behavior remain to be checked on the Mac mini.

Attempt publication distinguishes `verified` from `published`. A pointer-write
failure leaves the new artifacts verified but unpublished and preserves the
previous success pointer. If the pointer rename succeeds but the final state
write fails, the pointer remains authoritative and status reports the attempt
as published. A directory-fsync failure is marked as uncertain durability.
Prior `succeeded` records remain readable for migration compatibility.

To adopt the existing verified build metadata without changing its saved app
or archives, run:

```bash
bash "$HOME/recompilex-build.sh" migrate-baseline
```

The command checks the known `$HOME/RecompileX-Artifacts/1ef6d96957/` and
`$HOME/RecompileX-Builds/host-1ef6d96957/rxprobe-preflight/integrated-build/`
locations, then runs the full app-provenance, manifest, IPA and LiveContainer
ZIP verifier against source revision `1ef6d96957bd179e3a3ebc6d475b1315c4e8bcc9`.
It publishes a local pointer only after verification, refuses to replace a
different latest-success revision, and leaves missing or invalid baseline
files untouched. Filenames alone do not register a build.

`log` prints a bounded snapshot. `log --follow` then follows the pending log
through its revision-specific hard-link transition until the current attempt
reaches a terminal state and its output is drained. Ctrl-C stops only the
monitor, not the detached build.

The available read-only commands are:

```bash
bash "$HOME/recompilex-build.sh" status
bash "$HOME/recompilex-build.sh" log
bash "$HOME/recompilex-build.sh" log --follow
bash "$HOME/recompilex-build.sh" errors
bash "$HOME/recompilex-build.sh" artifacts
bash "$HOME/recompilex-build.sh" verify
bash "$HOME/recompilex-build.sh" doctor
bash "$HOME/recompilex-build.sh" help
```

These commands do not fetch, modify the checkout or start a build. `verify`
uses the existing full artifact and app-provenance validators and places its
temporary comparison manifest under the system temporary directory. The
default build acquires the lock before changing build state, requires a clean
`main` checkout, fetches `origin/main`, and accepts only an equal or
fast-forwardable revision. It never resets, stashes, force-updates or deletes
an existing build or artifact. It then runs the complete
`preflight-rxprobe.sh` gate, including the four Apple SDK Objective-C++ syntax
configurations, checks the exact existing LLVM cache key (pinned LLVM gitlink,
builder script hash, full Xcode version/build and deployment target), verifies
each cached archive as ARM64, initializes the pinned Zydis dependency, fetches
the pinned LLVM sources used by the app and invokes the existing full
`build-rx-probe.sh` and package verifier. A clean revision-bound preflight
stamp is passed to the integrated script, which skips only the duplicate host
suite.

An absent or incompatible LLVM cache fails without starting a rebuild. After
reviewing the reported mismatch, rebuilding must be explicitly authorized:

```bash
bash "$HOME/recompilex-build.sh" --allow-llvm-rebuild
```

This option invokes the pinned local LLVM builder only when the full cache
identity or archive validation fails. It reuses the configured ccache when
available; Ninja is required for this rebuild option. It does not change the
LLVM pin. `doctor` is read-only and reports missing Apple tools, Git state,
storage and LLVM cache compatibility.

Each attempt has revision-specific build, log and artifact paths under
`$HOME/RecompileX-Builds` and `$HOME/RecompileX-Artifacts`. Existing successful
artifacts, prior attempt logs, the compiled `.app` and the source-bound
non-installable recovery archive are retained. A same-revision success is
reverified and reused instead of compiling again. The complete application
remains the `rxprobe-toolchain-ipa` equivalent; the reduced RxProbe target is
not used. No game files are part of this workflow.

For physical acceptance after a successful local build, run `status`, inspect
the final paths with `artifacts`, then run `verify`. Import the resulting
LiveContainer ZIP on the iPhone and open RxProbe in LiveContainer. Preserve the
existing conversion/cache diagnostics and then retry the local PRAGMATA folder
conversion, recording whether translation completes, native compilation and
linking finish, and the resulting physical gameplay state. This Linux
workspace cannot execute the Mac-only driver, Xcode syntax checks or device
acceptance.

If native conversion stops, relaunch RxProbe before starting another attempt
and use the existing previous-conversion Copy/Export controls to save the
recovered journal locally. Preserve the last `compiler job started` record,
active job IDs, source size, worker limit, available-process-memory point
sample, current footprint, kernel lifetime peak, free-storage point sample,
last completed object count, elapsed time, and any failure/cancel state. The
internal Clang phase is not directly observable. Do not substitute an iOS
Analytics absence for a successful conversion, and do not include game files
or generated game source in the report.

The preflight selects `xcrun --find clang++`, uses the macOS SDK for host
tests, runs the host and sanitizer suites, generates a fresh base iOS Xcode
project, and checks target-scoped Release settings for RxProbe and RxReference
against `xcrun`'s selected iPhoneOS SDK. It also runs
`tools/ios/probe/preflight-objcxx.sh`: an AppleClang syntax-only compile of
`Main.mm` with base, toolchain-only, and complete toolchain/conversion/player
update definitions, plus `Player.mm`, targeting arm64 iOS 18.0. This catches
Objective-C++ and SDK declaration errors in those conditional paths before
LLVM preparation; it does not compile the C++ libraries, link targets, build
the app bundle or validate IPA packaging. The source-bound stamp lets the full
build skip only an identical duplicate host suite; the full toolchain project
still gets its own generated-settings check, compilation, unsigned-app checks,
app provenance, recovery archive, IPA/ZIP integrity verification and manifest
creation. `build-llvm-ios.sh`
reuses a prefix only when its pinned revision, script hash, Xcode version and
deployment target key matches. The pinned LLVM source-fetch step remains
necessary even on a prefix-cache hit because the RxProbe app compiles
`cc1as_main.cpp` from that checkout; the cached prefix does not include it.
The standalone gate runs before that fetch and before LLVM compilation. No
paid provider build is implied by these commands.

This script builds in a temporary directory, runs the C++ template/package
fixtures, checks malformed and streamed ZIP fixtures plus Python ZIP
interoperability, runs the existing probe-signature regression, and removes
its temporary binaries when complete. It also compiles the portable archive
and Mach-O generator with `-Wconversion -Wsign-conversion -Werror` so ZIP
width checks do not rely on implicit narrowing.

The current Phase A reader is deliberately bounded and memory-based. It
rejects ZIP64 and configures a 128 MiB input archive, 256 MiB expanded total
and 64 MiB entry limit for the small probe template. It uses the platform zlib
implementation (`-lz`); repository `3rdparty/ZArchive` stores a different
Zstandard format and is not an IPA ZIP library. The separate game-package path
uses streaming for large IPA members; this small challenge-template reader
remains bounded in memory.

### Phase A challenge IPA validation

After this source reaches `main`, the user can manually run either **RxProbe
unsigned IPA** in GitHub Actions or the matching **RxProbe unsigned IPA**
Codemagic workflow. This task does not start either build. Download both
`RxProbe-unsigned.ipa` and `RxProbe-unsigned.zip` and place the IPA in Files on
the iPhone. The ZIP may be used to import the unsigned base app through
LiveContainer; preserve the direct IPA as the packaging template.

1. Launch RxProbe with networking disabled. Tap **1. Bundled** and confirm the
   native reference returns 42.
2. Tap **2. Generate**. The app creates a new random challenge Mach-O and
   retains it in its cache. It also records the existing structural/signature
   diagnostics and the direct `dlopen` result; that uninstalled direct-load
   result is not the acceptance criterion.
3. Tap **3. Package IPA**, select the unsigned `RxProbe-unsigned.ipa` in Files,
   then save the uniquely named `RxProbe-Challenge-<UUID>.ipa` and
   `RxProbe-Challenge-<UUID>.ipa.zip` plus `RxProbe-Challenge-export.json`
   from the share sheet into Files. Packaging
   reports each stage, checks ZIP CRCs and bounds, verifies the challenge
   survived both archives byte-for-byte, and records the challenge, expected
   value, Mach-O description, SHA-256 and byte counts/hash of the IPA and ZIP.
   Tapping **3. Package IPA** while processing requests cancellation at the
   next archive checkpoint.
4. Import the exported ZIP through LiveContainer and sign/install it there.
   Launch the installed **RecompileX Challenge** app. It reports the original
   and installed dylib hashes (LiveContainer may update code signatures),
   performs `dlopen`/`dlsym` on the packaged `RxProbeChallenge.dylib`, calls
   `_rx_probe`, and records `PASS — returned N` only when `N` equals the
   challenge/expected value in the exported JSON. The bundled reference and
   interpreter cannot produce this packaged-mode pass.
5. Keep the JSON artifact and RxProbe's local `Documents/last-stage.txt` for
   the validation record. Do not upload game files, device logs, or the
   generated challenge binary. Record iOS/LiveContainer versions and whether
   import, signing and native execution succeeded. This validates Phase A only,
   not on-device game conversion or Dreaming Sarah acceptance.

Result: on December 16, 2026 this procedure passed on an iPhone Duo (iOS 27.3,
LiveContainer) with the run 10 template: challenges 1239 and 13777 each
returned `PASS`, and a third, 33277, did too. 13777 and 33277 ran entirely in
Airplane Mode, which accepts Phase A. A packaged challenge continues to `dlopen` even when RxProbe
cannot parse LiveContainer's re-signed code signature; the native return value
decides the result.

### Phase B game IPA packaging

`tools/ios/probe/GamePackage.*` packages a game library into an RxPlayer base
IPA without holding either file in memory. RxProbe's **4. Package Game** button
uses it: choose the unsigned RxPlayer base IPA (for example
`RxPlayer-unsigned.ipa`, or an existing unsigned RecompileX game IPA whose
`Game.dylib` is replaced) and the game library (`Game.dylib` or
`<TitleID>.dylib`) together in Files. The app tells them apart by their first
bytes.

The conversion app's game-artifact profile allows an individual expanded ZIP
member up to 3 GiB and keeps aggregate expanded IPA content at 3 GiB. ZIP32
archive records independently cap an archive/member at 4,294,967,294 bytes;
ZIP64 and the `0xffffffff` sentinel are rejected. These are conservative
packager bounds, not a promise that iOS or LiveContainer can install every
artifact at the bound. An earlier installed converter used a 1 GiB per-entry
default and rejected the large PRAGMATA library. The December 23 physical run
subsequently reports a 1,189,381,848-byte `Game.dylib`, a 443,485,195-byte
IPA and a 443,485,341-byte LiveContainer ZIP, with successful packaging. The
actual files are not mounted here, so these user-reported sizes are not an
independent archive/hash check. The base remains unsigned and unprovisioned;
the resulting IPA is unsigned and LiveContainer signs it. LiveContainer/iOS
loader maximums have not been established by the packaging bounds.

After a link, RxProbe preserves and validates a copy at
`Documents/RecompileX-Linked/<attempt UUID>/Game.dylib` plus `manifest.txt`.
The manifest records library digest/size, Mach-O identity and base IPA digest;
the unique recovery directory is never overwritten. If packaging fails, keep
that file and tap **4. Package Game**, then select the same unsigned base IPA
and the retained library in Files. This retries package/ZIP construction
without another compile. The packaging flow retains direct recovery-root input
paths rather than deleting them during picker cleanup. The separately stored
compiler cache remains untouched by package retries.

If the latest app was closed or the device rebooted during conversion, open
**Resume Conversion**, select the same local game folder and same base IPA,
and let the app validate the existing `Documents/ConvertCache/<title ID>`
objects. It reports each verified hit and miss reason before compiler jobs;
substantial remaining work requires an explicit in-app confirmation. A
compatible app update retains Documents. Completed atomically published object
and digest pairs can be reused. Translation output in per-attempt temporary
storage is regenerated, and an in-flight Clang job may have to repeat if it
did not publish a verified object before termination. A linked library already
preserved under `RecompileX-Linked` can instead be packaged directly.

The base must be a ZIP32 archive with exactly one `Payload/*.app`, the bundle
identifier `com.recompilex.player` and the executable `RxPlayer` (checked from
its `Info.plist`). The executable must be an unsigned ARM64 iPhoneOS
`MH_EXECUTE`. The archive must contain `libkernel.prx`, `libc.prx`,
`librx_runtime.dylib` and `libMoltenVK.dylib` in `Frameworks/`, and no code
signature or provisioning profile. Every member is checked as the Phase A
reader checks it: safe paths, case collisions, symlinks, encryption, ZIP64,
local and central records, data descriptors and overlaps.

The game library must be a thin, unencrypted ARM64 iPhoneOS `MH_DYLIB` for
iOS 18.0 or earlier. Its install name must be `@rpath/Game.dylib`. It must
export `_rx_module_base` and `_rx_guest_entry`, read from its export trie.
Every `@rpath/` or `@loader_path/` dependency must be a file in the base's
`Frameworks/`. Every other dependency must be under `/usr/lib/` or
`/System/Library/`. An ad hoc signature on the library is allowed, because
LiveContainer re-signs it.

Packaging copies each base member's compressed data unchanged while inflating
it to check its CRC. It deflates the library in 1 MiB chunks into
`Frameworks/Game.dylib` with mode 0755, in place of an existing one or at the
end. It then writes the central directory. The finished archive is read back:
every member's CRC is checked again, and the packaged library's SHA-256 must
equal the source's. It also verifies the stored LiveContainer ZIP around the
IPA, then promotes both outputs transactionally from a private temporary
directory. Cancellation is checked at every chunk. The bundle identifier is
unchanged, so importing the result replaces an installed RecompileX game with
the same identifier; keep the previous IPA in Files to restore it.

On Linux, packaging Dreaming Sarah's 33 MB `Game.dylib` into a 55 MB RxPlayer
base (422 members) took 2.0 s with a 13 MB peak resident size. The output was
deterministic, and every base member and the library were byte-identical when
read back with Python's `zipfile`. These were local files that are not in the
repository. `test_game_package.py` covers synthetic success, replacement,
streamed bases, determinism, refusal to overwrite, and rejection of missing
or unsupported dependencies, a wrong install name, architecture, exports or
minimum OS, encryption, symlinks, signed bases, missing runtime libraries,
members outside `Payload`, traversal, case collisions and corrupted data.

Phase B was physically exercised on December 16, 2026: RxProbe packaged the
user's Dreaming Sarah library and base, the output passed integrity checks,
and LiveContainer launched the game. The procedure above remains available
for repeat validation after future packaging changes; compare the packaged
library's SHA-256 with the exported `-package.json` record.

### Phase C on-device compilation and linking

Phase C runs clang and lld inside an app on the phone. The plan has five steps:

1. Make the generated C++ compile without SDK or C++ library headers. Done.
2. Generate the link inputs on the phone: small stub libraries made from the
   RxPlayer libraries' export tries, so the game links without the
   libraries' own files or an SDK. Done.
3. Drive clang and lld in-process from C++ on Linux first, against LLVM 18
   built from source, with the same API the phone uses. Done.
4. Build LLVM, clang and lld for iOS ARM64 once as static libraries. This is a
   macOS build and needs explicit authorization. Prepared.
5. On the phone: compile and link a small challenge, then one real Dreaming
   Sarah part, and compare the object with the Linux reference. Done:
   both were byte-identical, and Part0013 compiled in 4.83 s.

Step 1: with `RX_FREESTANDING` defined, `rx/Std.hpp` provides the standard
names the generated code uses from compiler builtins, and the generator no
longer includes `<cstdint>` in `Image.cpp`. The generated files then need
only the seven `rx` headers, which the compiler app can carry, and no clang
resource headers either. Compiled with
`-nostdinc -nostdinc++ -DRX_FREESTANDING` at `-O1` for
`arm64-apple-ios18.0`, all 33 generated Dreaming Sarah files and `Image.cpp`
are byte-identical to the objects built with the Linux C and C++ headers.
`convert_game.py` now uses these flags, so the PC converter compiles exactly
what the phone will, and `tools/ios/host-headers` is gone. The differential
tests pass with their generated code built this way
(`-DRX_TEST_FREESTANDING=ON`) and normally.

Step 2: `tools/ios/probe/LinkInputs.*` prepares everything lld needs besides
the game's objects. It reads every `.prx` and `librx_runtime.dylib` from the
base IPA's Frameworks, walks each export trie, and keeps a stub library: the
original Mach-O header, install name, build version and dependency commands,
and the export trie copied byte for byte, with no code or data. Copying the
trie keeps every export's flags (weak, thread-local, re-exported, resolver),
which a `.tbd` cannot: lld keeps only one of the weak and thread-local flags
of a `.tbd` symbol. It reads the objects' undefined symbols and the relinked
executable's `DT_NEEDED` order, chooses libraries exactly as `convert_game.py`
does (the runtime first, then the needed libraries in order, then the other
`.prx` files by name, keeping each one that provides a still-missing symbol),
and writes the chosen stubs, the runtime stub and a `libSystem.tbd` for the
remaining system symbols. On the phone, a remaining symbol that the running
system's libSystem does not export (checked with `dlsym`) is not put in
`libSystem.tbd`: dyld binds every import when the game library loads, so one
such symbol stops it from loading at all. `MissingImports.s` instead defines
each one as a stub that calls `NotImplemented_nid_no_patch` with its name,
the converter assembles it with the game's objects and links the library that
exports the handler, and the game stops with that name only if it calls one.
The conversion log and `convert.json` (`missingImports`) list them. A library that re-exports a whole library
(`LC_REEXPORT_DYLIB`) is refused; none of RecompileX's do. The link command is
the objects in name order followed by the written files.

On Linux, with the real RxPlayer base IPA and Dreaming Sarah's 35 objects, it
read 415 libraries and 100,868 exports in 3.4 s with a 31 MB peak resident
size and chose the same 17 libraries in the same order as the converter. Its
`libSystem.tbd` is identical, and lld linked against the 748 KB of stubs gives
a `Game.dylib` byte-identical to the one linked against the 30 MB of real
libraries. For every library the stub's export listing matches the
original's. `test_link_inputs.py` covers nested tries, every export flag, both
export-trie commands, object symbol kinds, `DT_NEEDED`, the selection rules,
quoting in `libSystem.tbd`, determinism, malformed input and cleanup; where
clang and `ld64.lld` are installed it also checks that linking against a stub
gives the same output as linking against the real library.

Step 3: `tools/ios/toolchain/Toolchain.*` compiles, assembles and links in one
process with no child processes, as an iOS app must. `Compile` hands the same
arguments `convert_game.py` uses to clang's driver, which plans the jobs, and
runs each job in-process: `-cc1` through a `CompilerInstance` and `-cc1as`
through clang's assembler entry point, `clang/tools/driver/cc1as_main.cpp`,
compiled from the LLVM sources. Darwin preprocesses `.s` files, so assembling
`Image.s` is two jobs. The driver's `-disable-free`, which leaks each
compile's memory on purpose, is dropped. The rx headers are served from memory
under `/recompilex/include`, so the app carries them inside its binary.
`CompileAll` runs the files on several threads, each with a 16 MiB stack
(clang recurses deeply on the large generated functions, and iOS gives other
threads 512 KiB), and stops scheduling after the first failure. `Link` calls
lld's `lldMain` with the Mach-O driver; lld recovers from its own fatal errors
and reports whether it can run again. Diagnostics are returned as text;
assembler messages still go to standard error. Linking is serialized, and so is
assembling, because `cc1as_main` installs a process-wide error handler.

On Linux it was built with `build-host.sh` against the clang and LLVM 18.1.3
shared libraries of the distribution and lld's Mach-O libraries built from the
`llvmorg-18.1.3` sources, whose headers it also uses. Compiled in-process from
in-memory headers, `Module.cpp` and `Part0013.cpp` are byte-identical to the
command-line objects; `Image.s` assembles to the same object as `clang` does;
and linking the 35 objects against the step 2 stubs, twice in one process
(0.24 s for both), gives the same `Game.dylib` as `ld64.lld`. The whole title
then ran in one process (`toolchain_host game`): the 32 parts, `Module.cpp`
and the regenerated `Image.cpp` compiled from in-memory headers on two
threads and `Image.s` assembled in 70 minutes on this 2-core machine
(Part0029 alone took 59 of them), and the link took 0.09 s. All 35 objects
and the `Game.dylib` are byte-identical to the converter's.
`test_toolchain.py` checks in-memory headers, error reporting, preprocessed
assembly with `.incbin`, repeated and failing links, and a small game built on
two threads, comparing each object and the library with the command-line tools
where they are installed. The tests need an LLVM build, so they are not part
of `test-host.sh`.

The following records the initial Phase C build plan. Its early wording that
step 4 had not run is superseded by the completed Apple build and device
evidence recorded later in this section. `3rdparty/llvm-project` is pinned to
the `llvmorg-18.1.3` release commit (`c13b7485b87909fcf739f62cfa382b55407433c0`; the tag itself is the annotated tag object `ae96967d…`) with
`update = none`, so `git submodule update --init` and the existing iOS builds
skip it; `tools/ios/submodule_status.py` now accepts an optional submodule at
the top level as well as inside another submodule. `tools/ios/build-llvm-ios.sh <prefix>`
fetches only that revision's LLVM, clang, lld and CMake sources (sparse,
depth 1, about 300 MB), builds `llvm-tblgen` and `clang-tblgen` for the Mac,
then builds clang, lld and the AArch64 back end for `arm64-apple-ios18.0` as
static libraries (tools, tests, plugins, ARCMT, the static analyzer,
`libclang`, `c-index-test`, app-bundle executables and optional compression
and terminal libraries are off), and installs their
headers, archives, LLVM's `LICENSE.TXT` and a manifest into the prefix. A
prefix whose manifest key (revision, script hash, Xcode version and
deployment target) matches is reused. With `RX_LLVM_IOS_PREFIX` set,
`build-rx-probe.sh` builds RxProbe with the toolchain, the rx headers embedded
(`EmbedHeaders.cmake`), `cc1as_main.cpp` from the submodule and LLVM's
license in the bundle, and adds two buttons:

- **5. Compile Challenge** writes two small C++ files that use the rx
  headers, compiles them on two threads and links them into
  `RxProbeChallenge.dylib` in-process, then **3. Package IPA** packages it as
  in Phase A (its record names the generator and omits the hand-built image's
  layout). After LiveContainer import, the packaged app must return the
  random value natively.
- **6. Compile Part** takes one generated `.cpp` part and its `Module.hpp`
  from Files, compiles the part on the phone and shares the object and a JSON
  record with its SHA-256 and time, to compare with the Linux object.

The run is `rxprobe-toolchain-ipa` on Codemagic (M2, 5 jobs, 120-minute cap,
prefix and ccache cached) or **RxProbe with on-device toolchain** in GitHub
Actions (manual, `main` only, 300-minute cap, prefix and ccache in the
Actions cache; free for this public fork). A first run builds LLVM, about
2,500 compile steps: roughly 40 to 70 minutes on Codemagic's M2 or 2 to 3
hours on GitHub's 3-core `macos-15`. Later runs reuse the prefix. Risks that
only the run can settle: whether LLVM 18.1.3 cross-builds for iOS without
patches (its process code already handles iOS, and no library calls
`system()`), the size of the app's link with the LLVM archives, and the
stack, memory and time on the phone. Without the prefix, RxProbe builds as
before.

### Phase D on-device conversion

`tools/ios/convert/Convert.*` runs the whole of `convert_game.py` in one
process, in the same order and file layout: copy the base IPA into its work
folder and check it, unwrap `eboot.bin`, relink it, translate it to C++, write the guest image, compile and assemble on all
cores, write the link inputs from the base IPA, link `Game.dylib`, then
package the IPA and the LiveContainer ZIP. Nothing runs as a child process.

- **Unwrapping** is `tools/ios/convert/SelfUnwrap.*`, a C++ port of
  `tools/unwrap_self.py` that keeps its integer semantics (128-bit
  arithmetic, Python's floor modulo), its entropy check and its messages.
  `test_self_unwrap.py` runs the script's own 115 tests against the port
  through a shim; 9 of them inject faults into Python internals (`io.open`,
  `Path.replace`, `secrets.token_hex`, the stream objects or the padding
  constant) and are skipped by name. Only already-decrypted containers are
  accepted, as before.
- **Relinking** calls `Relinker::Conversion` with the options the command
  line uses for `--no-patches` and the converter's empty `sce_module` folder.
- **Translating and the guest image** call `rx::DiscoverFunctions`,
  `rx::TranslateSplit` and `rx::WriteGuestImage`, with the converter's part
  count (four per job, at least 32) and entry point.
- **Compiling, link inputs, linking and packaging** are Phase B and C's
  `CompileAll`, `WriteLinkInputs`, `Link`, `PackageGame` and `WrapStored`.
- **The base IPA** is copied into the work folder and checked with
  `InspectBase` first, and the later stages read only that copy. On the
  iPhone the document picker's copy sits in a temporary folder that iOS may
  clear while the app runs: the first phone run compiled all 35 files and then
  found the base gone. Any Phase B game IPA also works as the base; its
  `Game.dylib` is replaced. Every stage logs its time as `<stage> done in N s`.
- **Physical acceptance.** On December 17, 2026 the iPhone (A20 Pro, three
  jobs) converted Dreaming Sarah offline in 1,625.9 s, almost all of it
  compiling, and the converted game was played. Its `Game.dylib` matches the
  Linux link in code and data; only `__unwind_info` and the UUID differ,
  because lld's order for compact-unwind entries at the same address depends
  on the host C++ library. Compare `__text` and the data sections, not the
  whole file, when checking a phone conversion against Linux.

With `RX_LLVM_IOS_PREFIX`, RxProbe also builds the relinker library, Zydis
(the workflows check out `3rdparty/zydis`) and the converter, and gains
**7. Convert Game**: choose the game's folder (with `eboot.bin` and
`sce_sys/param.json`), then the unsigned RxPlayer base IPA. RxProbe converts
with up to three jobs (the largest part needs about 1.5 GB and sets the total
time on its own, so more jobs would add memory but not speed), keeps the
screen on, and shares
`RecompileX-Game-<id>.ipa`, its ZIP and a JSON record of the stages, times and
hashes; tapping the button again cancels at the next checkpoint. The bundle
identifier is the base's, so importing the ZIP replaces the installed game.

## Phase E: PS5 package inspection

RxProbe's **Inspect PS5 PKG** action opens a local document with read access
without copying a potentially large package. `tools/ios/probe/PkgInspector.*`
identifies formats from bytes, not filenames. It recognizes PS5 finalized FIH
packages, LIH patch images and standalone CNT metadata containers; it reports
common ZIP, 7z, RAR, gzip, bzip2, xz, zstd and tar signatures as ordinary
archives, identifies reviewed PS4 PKG content types, and reports unknown
signatures as unsupported. It checks 64-bit ranges and segment overlap against
the actual file and distinguishes incomplete inputs (including missing or
truncated split segments) from malformed metadata. A `.pkg` suffix is not
evidence of a PS5 package.

The inspector itself performs no network operations. RxProbe wraps inspection
and folder conversion in `NSFileCoordinator` reads and balances security-scoped
access. A Files provider can still perform its own activity for a cloud-backed
item, so an offline operation must select a package or game folder already
stored on the device (for example, under **On My iPhone**).

When the CNT layer is present and readable, inspection reports Content ID,
the Title ID parsed from that identifier, the FIH format version, a
`contentVersion` or `version` from an accessible `param.json` entry, entry
count, raw content type/flags and a conservative content class. Update flags
take precedence; the current known mappings are CNT content type `0x20` for a
base game and `0x21`/`0x22` for DLC. Other values remain unknown. PS4 type
values `0x1A`, `0x1B`, `0x1C` and `0x1E` identify a PS4 package; that does not
enable PS4 conversion. Metadata state and payload state are reported
separately. A readable title or Content ID never makes a package convertible.

The E2 API, `RxPkg::ExtractPlaintextMetadata`, streams only named, unprotected
entry files from an accessible standalone CNT metadata container. It uses
checked offsets, bounded chunks, free-space preflight, cancellation/progress,
case-insensitive collision checks and fd-relative no-follow output traversal.
All non-ASCII entry names are conservatively refused so Unicode-normalization
collisions cannot reach the filesystem. A retained source descriptor and
dev/inode, size, modification-time and change-time checks bind inspection to
extraction; source replacement, truncation or modification aborts
publication. Staging is private, output files and directories are flushed,
and atomic no-replace promotion ensures a concurrently created destination is
preserved. Existing path-based host calls keep their strict component-by-
component no-follow parent walk. The two iOS routes use a separate trusted
application-anchor call: `Main.mm` opens the Foundation-provided temporary or
Documents directory directly with `O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW`, then
passes that retained descriptor and the OS-provided directory identity path
to C++. The extractor does not open `/` and walk restricted application
sandbox ancestors. It directly reopens the trusted root to compare dev/inode
before publication; all descendants, staging and cleanup remain relative to
the retained descriptor with `O_NOFOLLOW`. This trust applies only to the
application-selected root, never package-provided paths. Anchor diagnostics
identify the extraction stage and operation, errno and description, and
whether the trusted application anchor was established, without printing its
private absolute path. Its hard ceilings are
65,536 entries, 64 MiB of parsed metadata and 4 MiB per streaming chunk. The
standalone CNT API does not read the finalized PKG PFS. Its named entries may
form a basic game directory if they include `sce_sys/param.json` and an
`eboot.bin` candidate; this does not mean the container is a supported retail
game package or that conversion is ready.

RxProbe's **Extract Plaintext CNT** action calls the same transaction engine
on a locally selected standalone CNT. It directly opens the Foundation-
provided Documents directory and writes a new UUID-named child relative to
that descriptor. The app exposes Documents in Files using `UIFileSharingEnabled`
and `LSSupportsOpeningDocumentsInPlace`. Existing output is never replaced.
The action runs asynchronously, coordinates the source read, balances
security-scoped access, shows bounded byte-progress updates and can be
cancelled at extraction checkpoints. The output summary distinguishes
directory structure, preliminary game-input eligibility and full conversion
readiness. An eligible folder can be selected through the existing **7.
Convert Game** folder route; that route still runs its authoritative SELF
unwrap and native conversion checks. Metadata extraction never bypasses those
checks or marks full conversion readiness.

`ValidateGameDirectory` distinguishes structure checks from executable
compatibility. A valid non-symlink game root, `sce_sys/param.json` and Title ID
establish basic directory structure. The preliminary `eboot.bin` check uses a
64 KiB streaming buffer and scans no more than 512 MiB, without allocating the
whole executable. It reports a bounded x86-64 SELF/ELF header as a **candidate**,
not as a fully compatible executable. Inputs above the scan ceiling are
reported as not checked so this preflight does not claim to reject them; the
existing conversion route remains authoritative and performs the complete
`UnwrapSelf` segment validation. A candidate is only eligible for that full
conversion check. Full conversion readiness remains unassessed until player,
linker and toolchain inputs are checked. Metadata extraction never reports a
converter-ready game. The existing **7. Convert Game** folder route remains
intact and reruns the authoritative unwrap/conversion checks.

`UnwrapSelf` still receives the complete executable during conversion. It
holds the input and output vectors and may construct zero-fill and temporary
segment buffers; therefore its peak memory grows with executable and segment
sizes and is not bounded by the 512 MiB preliminary scan ceiling. Do not read
that ceiling as a mobile-safe conversion budget. A streaming or explicit
conversion-memory budget remains future work; the accepted folder conversion
route is unchanged in this review.

Metadata extraction currently does not resume across app termination because
the supported CNT metadata containers are small and extraction commits as one
transaction. A future full payload extractor must bind checkpoints to the
source file identity and a cryptographic source fingerprint, and must recheck
every completed output's path, size and digest before resuming. A path-only
resume marker is not sufficient.

The inspector does not parse, decrypt or extract the PFS game filesystem.
FIH header signature mode is reported separately and is not proof of payload
encryption; PFS remains unsupported because its payload layout and
accessibility are unverified. CNT entry encryption flags are reported as
protected only for the entries they mark. It adds no key handling, DRM bypass,
Python or .NET runtime.
### Physical PKG inspection and accepted CNT correction

The user reports that the CNT `0x0100` structural-descriptor correction passed
read-only inspection on iPhone for both original local PRAGMATA packages. Each
was opened without copying. All 43 declared table records parsed and both
public versions were recognized.

| Field | Base game | DLC |
| --- | --- | --- |
| Timestamp | 2026-12-20 19:04:20 UTC | 2026-12-20 19:07:11 UTC |
| File / size | `UP0102-PPSA02530_00-PRAGMATA00000000-A01200-V01200.pkg` / 33,905,156,566 bytes | filename not supplied / 1,124,227 bytes |
| Result | PS5 finalized PKG; `state=protected`; `metadata=protected`; `payload=unsupported` | PS5 finalized PKG; `state=protected`; `metadata=protected`; `payload=unsupported` |
| Classification / IDs | base-game; Title ID `PPSA02530`; Content ID `UP0102-PPSA02530_00-PRAGMATA00000000` | DLC; Title ID `PPSA02530`; Content ID `UP0102-PPSA02530_00-PRGMATADLCDUPLEX` |
| Public version / signature | `01.200.000`; signature mode `0x00` | `01.000.000`; signature mode `0x00` |
| Entry table | 28 declared; 28 parsed | 15 declared; 15 parsed |
| Elapsed | 0.02 s | 0.02 s |
| Available-process-memory samples | 8,565,225,608 before; 8,563,669,104 after | 8,562,063,424 before; 8,559,884,352 after |

Both reports say public metadata is readable and that the PFS payload layout
is unsupported with no payload extracted. The state and metadata labels remain
conservative because protected entry flags are present. Memory values are
point samples, not peak measurements. These tests physically accept the CNT
structural descriptor correction and public version recognition; they do not
establish complete protected metadata access, package authenticity, PFS
accessibility, extraction, conversion readiness or gameplay.

The iPhone summary and structured host output expose public header metadata
readability, complete CNT table validation and the count of parsed entries
marked protected separately from aggregate state and payload status. The aggregate status is
not relaxed. Synthetic host coverage confirms that readable header/version
data and a validated table remain visible with a protected entry, and that
standalone extraction still rejects the protected container. This reporting
refinement has not yet been compiled with Apple's SDK or retested on iPhone.

### Earlier physical diagnostic reports (superseded)

These December 20 reports were made before the structural-descriptor correction
and remain here as development history. They are superseded by the accepted
reports above.

| Field | Base game | DLC |
| --- | --- | --- |
| Timestamp | 2026-12-20 11:34:50 UTC | 2026-12-20 11:37:50 UTC |
| File / size | `UP0102-PPSA02530_00-PRAGMATA00000000-A01200-V01200.pkg` / 33,905,156,566 bytes | filename not supplied / 1,124,227 bytes |
| Recognition | PS5 finalized PKG; state unsupported; metadata unsupported; payload unavailable | PS5 finalized PKG; state unsupported; metadata unsupported; payload unavailable |
| Classification / IDs | base-game; Title ID `PPSA02530`; Content ID `UP0102-PPSA02530_00-PRAGMATA00000000` | DLC; Title ID `PPSA02530`; Content ID `UP0102-PPSA02530_00-PRGMATADLCDUPLEX` |
| Version / signature / timing | version unavailable; signature mode `0x00`; 0.03 s | version unavailable; signature mode `0x00`; 0.01 s |
| Entry count | 28 declared; 4 parsed | 15 declared; 4 parsed |
| Failing record | index 4; ID `0x0100`; flags `0x60000000` / `0x0`; name offset 0 | index 4; ID `0x0100`; flags `0x60000000` / `0x0`; name offset 0 |
| CNT/table | CNT base `0x7DD090000`; table `[0x7DD093560,0x7DD0938E0)`; record offset `0x3560`; size 896 (`0x380`) | CNT base `0x80000`; table `[0x83560,0x83740)`; record offset `0x3560`; size 480 (`0x1E0`) |
| Absolute record range | `[0x7DD093560,0x7DD0938E0)`, exactly the table | `[0x83560,0x83740)`, exactly the table |
| Declared body | `[0x7DD092000,0x7E1520000)` | `[0x82000,0x110000)` |
| Available process memory | 8,569,616,496 before; 8,566,814,808 after | 8,560,113,704 before; 8,559,900,712 after |

Each record spans exactly `declared entry count × 0x20`: `28 × 32 = 896`
bytes for the base and `15 × 32 = 480` for the DLC. Both table ranges lie
inside the declared body. This comparative evidence is consistent across the
roughly 30,159× size difference. The memory readings are point samples, not
peak use. These results do not prove package authenticity, complete metadata,
version access, payload accessibility or conversion readiness.

#### Verified `0x0100` semantics and parser rule

The pinned [LibProsperoPKG CNT format document, sections 2.1–2.3](https://github.com/SvenGDK/LibProsperoPKG/blob/748eabf1b7d17819528cabf367d8e27109d8fce3/docs/ps5-pkg-format.md#L38-L85)
defines the header's 0x18 field as the entry-table offset, the table records as
fixed 0x20-byte records, and ID `0x0100` as `Metas`. The independent
[Packwright CNT builder at commit `216d0b1`](https://github.com/itsmemac/Packwright/blob/216d0b18968a1642db8bad326b2da3666bda6455/src/Packwright.Pkg/Writer/CntBuilder.cs#L85-L120)
allocates its Metas record as `entryCount × 32` bytes and writes that record's
offset to header field 0x18. This establishes the observed self-referential
record as the CNT table descriptor. The parser accepts only one unprotected
`0x0100` record whose CNT-relative offset equals the header table offset and
whose size equals the complete table size. It marks the record structural,
excludes that exact self-reference from ordinary data-overlap checks, and
never extracts it as a file.

No overlap check was removed globally. A duplicated descriptor, protected
`0x0100` record, wrong offset or size, partial table overlap, or overlap from
any non-structural record is still rejected. Checked 64-bit arithmetic, table,
header, body and file bounds, source identity, cancellation and transactional
publication are unchanged. The code tests include different entry counts and
table locations, a descriptor above 32 GiB, invalid and duplicate descriptors,
partial and ordinary overlaps, truncation, metadata preservation and ensuring
the structural table is not emitted as an extracted file.

The format source and Packwright are GPL-3.0-family; LibProsperoPKG is
GPL-3.0-or-later. Their facts were reviewed without copying source or adding
their dependencies. RecompileX remains GPL-2.0-only. No package bytes were
placed in fixtures.

#### Validation and integration status

`bash tools/ios/probe/test-host.sh` passed 310 host cases: 298 passed and 12
existing skips. The dedicated CNT/PKG suite now has 70 passing cases. All 70
also passed ASan/UBSan with LeakSanitizer disabled. GCC strict
`-Wconversion -Wsign-conversion -Werror` checks passed. New fixtures cover
direct directory descriptors, temporary/Documents-style roots, an aliased
ancestor rejected by the strict path API but accepted through a retained
trusted descriptor, anchor/path identity mismatch and replacement, untrusted
final symlinks, concurrent destination creation, cancellation and cleanup.
The deterministic alias fixture is not a simulation of iOS EPERM.

On December 21, 2026 at 02:13:11 UTC, the user reported a physical iOS 27.3
LiveContainer self-test: source and manifest hashes matched, 6/6 entries
parsed, 0 files extracted, and cleanup passed. The exact failure was
`component[0] private`, EPERM / errno 1 during the old root-to-leaf parent
walk. Available-process-memory samples were 8,571,877,584 before and
8,570,910,928 after; they are point samples, not peak memory. The new iOS
flows directly open the OS-provided application directory and pass its
retained descriptor into the shared transaction engine. This Linux workspace
cannot compile Objective-C++ for iPhoneOS or establish whether the direct
Foundation path opens and revalidates successfully under LiveContainer. No
physical extraction acceptance is claimed.

CMake keeps `PkgInspector.cpp` and the native self-test implementation in
always-built `probe_image`. The full-toolchain configuration still includes
`rx_convert` and `RxPlayerUpdate`; the application keeps **7. Convert Game**,
**8. Update RecompileX**, **Inspect PS5 PKG** and **Extract Plaintext CNT**, and
adds **Test Plaintext Extraction**. The standard integrated workflow remains
Codemagic **`rxprobe-toolchain-ipa`** (“RxProbe with on-device toolchain”).
No build or workflow dispatch was initiated. A future full integrated build
may be needed for physical validation, but it is not recommended from Linux
host success alone. First run the local Mac preflight and build procedure in
the section above, review its Apple-target settings and package output, then
reassess the smallest user-authorized validation. The workflow must remain
`rxprobe-toolchain-ipa`. The corrected parser was physically accepted for both
packages; finalized PFS access and conversion remain unsupported.

#### Self-contained offline plaintext extraction self-test

The integrated RxProbe build runs `create-synthetic-cnt-fixture.py` at build
time and embeds the deterministic CNT and `.selftest-manifest` at the flat
`RxProbe.app` bundle root. The generated CNT is 278,880 bytes and the expected
SHA-256 manifest is 466 bytes (279,346 bytes total). Their fixed digests are
`978485529ae58b6c9753a46b371b0b9e8e653efaf8c9b1d4b894548c9e5c70ba` and
`3eb8ad683182efe52cba230d80276c5f8b4d0a020b1b147fc64b138e58eeeb6b`.
The manifest lists each of the four synthetic files. No commercial game data
is present. Python is used only by the existing build-time generator; the
on-device test is native C++ and does not need Python, a separate fixture,
Files selection, or network access.

After a user-authorized build of the full `rxprobe-toolchain-ipa` workflow is
installed through its matching LiveContainer ZIP, turn on Airplane Mode and tap
**Test Plaintext Extraction**. Expect `PASS`, six declared and six parsed CNT
records, four extracted files, four individual expected/actual SHA-256 matches,
verified fixture and manifest hashes, valid basic directory structure, and a
preliminary executable candidate. The report must say full conversion readiness
is **not established**, output cleanup passed, and include elapsed time plus
before/after system-reported available-process-memory point samples (not peak
memory). The self-test directly opens the Foundation-provided app temporary
directory, creates a unique private scratch directory relative to its retained
descriptor, extracts beneath a second retained scratch descriptor, and removes
only that identity-verified scratch directory on every outcome. It can be run
repeatedly. Tap the action again while active to request cancellation; the test
may finish before a cancellation tap can be observed. Host tests exercise
cancellation and cleanup.

The user reports that the December 21, 2026 02:13 run verified both embedded
resource digests and parsed all six records, but extracted zero bytes because
opening `/private` during root-to-leaf traversal failed with `EPERM`. The
December 21, 04:17 run physically exercised the descriptor-anchored correction:
it extracted four files and reported 264,955/264,955 bytes, verified the source
and manifest digests, and passed directory-structure validation. It then failed
the self-test because extraction reported folder-input eligibility false while
a subsequent validation reported a preliminary candidate. The report did not
include individual extracted-file hashes. Cleanup passed in 0.01 s. The
reported available-process-memory samples (8,572,139,728 before and
8,570,452,176 after) are point samples, not peak measurements.

Source review found both validation calls use the same directory validator and
the same output. Extraction supplied the CNT-inspected title ID; the later
self-test supplied the pinned synthetic `PPSA00000`, already checked during
inspection. The validator sets preliminary candidate and eligibility together,
so no deterministic code branch explains the device disagreement. A visibility
or timing difference after publication is possible but unconfirmed. The self-
test now performs one authoritative directory validation after the extraction
transaction returns, including the executable classification, eligibility bit,
and detailed validation message. The extraction transaction itself no longer
performs a second directory pass. It attempts all four member hashes after
extraction before evaluating eligibility assertions, and reports each hash
result and the failed assertion. A host regression forces a title mismatch to
verify all four file digests are still reported while overall status remains
FAIL. The existing **7. Convert Game** route passes its selected directory to
`RxConvert::ConvertGame`; the preliminary candidacy check is not its full SELF
or conversion validator. Full conversion readiness remains unestablished.

The self-test extraction and directory-eligibility correction has not been
Apple-compiled or physically retested. Retest both **Test Plaintext Extraction**
and manual **Extract Plaintext CNT** under LiveContainer before marking the
self-test accepted. For the manual route, select an original authorized
unprotected standalone CNT and verify the new Documents folder and its files;
never use the protected PRAGMATA packages as extraction fixtures. The old
December 20 generic ancestor report and December 21 `/private`/EPERM report
remain historical evidence.
Artifact verification requires both embedded resources at the exact flat
bundle paths, checks their fixed hashes and size bounds, and checks the final
IPA's app file inventory, bytes and permissions against the built `.app`. The
provenance manifest covers the resources. The user reports that an Xcode 26.6
/ iPhoneOS SDK 26.5 ARM64 build of source
`78c34a8226001d140482bd49d388660ef2d8ca08` completed compilation/linking and
that its compiled-app provenance and non-installable recovery archive
verified. Final artifact verification failed because the verifier expected a
`Resources/` child while the IPA contained both resources at the app root.
The user reports IPA CRC/integrity success and matching pinned resource sizes
and hashes; these checks did not establish complete artifact verification or
physical self-test execution at that stage. The later physical run and its
extraction failure are recorded above. CMake's resource location, the verifier and
native `NSBundle` lookup now agree on the flat layout. Host fixtures reproduce
the actual IPA paths and preserve strict digest, size, permission, inventory
and provenance checks. The compiled `.app` and recovery archive were not
available in this workspace, so package-only recovery has not been exercised
against the actual candidate. If the retained archive passes source-bound
provenance validation, use the package-only procedure below to avoid another
compile. Otherwise, one corrected integrated build may be needed. Linux
tests cannot establish Apple's generated resource-copy behavior for the
changed CMake location or the current alias-path behavior on iOS.

The manual **Inspect PS5 PKG** and **Extract Plaintext CNT** actions remain.
Manual extraction still accepts only an accessible standalone CNT containing
named unprotected records and writes a new non-overwriting folder under RxProbe
Documents. Finalized retail PKG PFS payloads and protected entries remain
unsupported. The synthetic `eboot.bin` only tests preliminary candidacy; do
not pass it to **7. Convert Game** or describe the fixture as playable. The
existing folder conversion route retains its authoritative SELF, relink,
compiler and compatibility checks.

The mandatory integrated workflow is **`rxprobe-toolchain-ipa`** (“RxProbe
with on-device toolchain”). It must continue to include **7. Convert Game**,
**8. Update RecompileX**, native LLVM/Clang/LLD, conversion caching,
PlayerUpdate.zip, game library, LiveContainer behavior, file-game installation
and display/diagnostic functionality. Do not use the reduced
`rxprobe-unsigned-ipa` workflow for this test. Do not use the protected
PRAGMATA packages as extraction fixtures.

### Format sources and licenses

The implementation is independent C++ and does not copy project code.
Packwright's `PkgPackage.cs`, `PkgContainerCheck.cs`, `Ps5PkgReader.cs`,
`Ps5PkgModels.cs`, `LibraryItem.cs` and `CntBuilder.cs` at commit
[`216d0b18968a1642db8bad326b2da3666bda6455`](https://github.com/itsmemac/Packwright/tree/216d0b18968a1642db8bad326b2da3666bda6455)
were reviewed for FIH/LIH/CNT layout and public content classification. In
particular, `PkgPackage.cs` adds the parsed entry offset to the CNT base and
uses record ID `0x0200` for the entry-name table. `CntBuilder.cs` writes the
`0x0100` Metas record with `entryCount × 32` bytes and puts its offset in the
header's CNT table-offset field. LibProsperoPKG's pinned
[`docs/ps5-pkg-format.md`](https://github.com/SvenGDK/LibProsperoPKG/blob/748eabf1b7d17819528cabf367d8e27109d8fce3/docs/ps5-pkg-format.md#L38-L85)
also identifies `0x0100` as Metas and documents 0x20-byte table records. The
code accepts only that exact full-table self-reference. Packwright is an
implementation reference, not a claim that arbitrary overlaps are legal. The
project is GPL-3.0 and its package reader depends on
LibProsperoPkg; neither its implementation nor dependency was reused. LibProsperoPKG's README and
license at commit
[`748eabf1b7d17819528cabf367d8e27109d8fce3`](https://github.com/SvenGDK/LibProsperoPKG/tree/748eabf1b7d17819528cabf367d8e27109d8fce3)
were reviewed; it is GPL-3.0-or-later and was not reused. PKG Viewer was
reviewed at commit
[`a52cd3e3cb00fbfb284044112a5a2ce41217d1ca`](https://github.com/Loopayeh/pkg-viewer/tree/a52cd3e3cb00fbfb284044112a5a2ce41217d1ca);
its license is MIT, but its README describes PS5 packages as view-only and
its Python/Tk/Pillow implementation is not part of the native runtime. PS4
header/content-type facts were checked against the `PS4PKG.bt` format
description in GPL-3.0-family LibOrbisPkg; no source was copied. RecompileX
remains GPL-2.0-only and adds no third-party runtime dependency.

Synthetic host fixtures cover PS4, FIH, LIH and CNT, metadata-only and
per-entry protected states, malformed/truncated and split-like inputs, 64-bit
sparse offsets above 4 GiB and 32 GiB, range overflow, case-insensitive and
Unicode path collisions, symlinked ancestors, source replacement/modification,
destination/staging replacement races, storage preflight and cancellation
cleanup. PackageSource move assignment and constructor-failure tests check
descriptor cleanup. SELF fixtures exercise invalid, truncated,
unsupported-machine and title-mismatched game inputs; a sparse large-file case
checks that preliminary validation does not allocate the executable and that
the 512 MiB ceiling is reported as “not checked.” Five new parser regressions
exercise the `0x0100` descriptor at the observed fourth-index position, different
table sizes and locations, exact descriptor matching, duplicate/incorrect/
partial descriptors, >32 GiB absolute offsets, truncated input and extraction
exclusion. Existing cases retain ordinary and partial overlap rejection,
metadata preservation, CNT-relative offsets, malformed names-table ranges and
entry-to-entry overlap checks. The earlier dedicated suite passed 56 cases.
The current full applicable host suite reports 310 cases: 298 passed and 12
existing skips; the dedicated CNT/PKG suite has 70 cases, and all 70 passed
ASan/UBSan with LeakSanitizer disabled. GCC strict conversion warnings passed;
`clang++` is not installed in this workspace. The Linux tests do not establish
Apple compilation, Darwin directory-fsync behavior, iOS file-provider
behavior, or successful direct opening/revalidation of Foundation-provided
temporary and Documents roots. They also do not establish retail package
access or PRAGMATA PFS/extraction compatibility. The exact physical
`/private`/EPERM report and the descriptor-anchor correction are recorded
above.
The supported unprotected metadata extraction path is covered end to end with
original synthetic fixtures, including rejection of malformed tables and
protected entries before publication; no authorized real unprotected CNT input
was available.
The protected PRAGMATA packages were only inspected and were not extracted.

On Linux, `convert_host` converted Dreaming Sarah's original `eboot.bin`
against the RxPlayer base IPA in one process in 3,955 s with two jobs:
unwrap 0.03 s, relink 0.23 s, translate 1.05 s (7,539 functions, 706,931
instructions), image 0.07 s, compile 3,950 s (35 files), link inputs 0.43 s,
link 0.08 s and package 2.8 s. Every stage matches the command-line path from
the same sources: the unwrapped ELF, `app.elf`, the 34 translated files and
the image files are byte-identical to `unwrap_self.py`, the relinker, `rx` and
`rx_image`; the compiled objects to `clang`; `Game.dylib` (SHA-256
`a8e37a322e97a08c39aeba1318fcaf8a85d77f2d3768dea7de24dbabcf3b34af`) to
`convert_game.py`'s link against the real libraries; and the IPA and ZIP to
`game_package_host`.

## Brand an existing unsigned IPA

The RecompileX artwork can be applied to the known-good Dreaming Sarah IPA
without compiling native code or changing game data. The tool updates only
`Info.plist` and adds icon PNGs; it verifies the ZIP and checks every existing
member hash before writing a separate IPA. Game code, runtime libraries, all
414 PRXs, game resources and build manifests remain byte-for-byte unchanged.
Signed or provisioned apps are rejected because changing their app metadata
would invalidate the signature. The utility then calls the shared unsigned-IPA
packager to produce the ZIP used for LiveContainer import.

On WSL, keep the original IPA and choose a new output path:

```bash
cd "$HOME/RecompileX"
INPUT="${INPUT_IPA:?set INPUT_IPA to the local unsigned IPA}"
OUTPUT="${OUTPUT_IPA:?set OUTPUT_IPA to a separate output path}"
test -f "$INPUT"
test ! -e "$OUTPUT" && test ! -e "${OUTPUT%.ipa}.zip"
python3 tools/ios/brand-unsigned-ipa.py --ipa "$INPUT" --output "$OUTPUT"
```

The matching LiveContainer ZIP is written beside the chosen output IPA. The branding
metadata uses Apple's standard
`CFBundleIcons` and `CFBundleIconFiles` entries; LiveContainer's current
packaging path rewrites the first 60-point icon entry and the iPad 76-point
entry, both of which are present in the generated icon set.

## Stage 1: the libraries

### Building

The iOS build is a cross build: it runs on a Mac and makes code for the iPhone. Some steps of the build run small programs that generate code (the NID patcher, the glslang shader compiler, the SQLite parser generators). A program built for the iPhone cannot run on the Mac, so those are built for the Mac first:

```
tools/ios/build-host-tools.sh ../host-tools
tools/ios/build-ffmpeg.sh ../ffmpeg-ios
cmake -S . -B build-ios -G Ninja \
  -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=18.0 \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
  -DANYPS5_HOST_TOOLS_DIR=../host-tools -DFFMPEG_PREBUILT_DIR=../ffmpeg-ios
cmake --build build-ios --target libs -- -k 0
```

The **iOS libraries** workflow (`.github/workflows/ios-libs.yml`) does the same on GitHub. It only runs when started from the Actions tab. With *keep going* on, it builds everything it can and the run summary lists every library that failed and why, grouped by kind.

### One library without a Mac

`tools/ios/build_library_cross.py` builds a single game library on Linux, without an
Apple SDK. It takes the exports, the imports and the version numbers from the
libraries of an existing player IPA, and stops when the result differs from the
library it replaces in architecture, platform, install name, dependencies or exports.

```
git clone --filter=blob:none https://github.com/ziglang/zig ../zig
git -C ../zig checkout 18ce961fca33704095d3d09ddbc34703164812d0
git clone --filter=blob:none --branch llvmorg-18.1.3 https://github.com/llvm/llvm-project ../llvm
tools/ios/build_library_cross.py --library libSceJson2 --source Export.cpp --source InventoryExports.cpp \
  --player RxPlayer-unsigned.ipa --zig ../zig --llvm ../llvm --out built
```

It needs clang, lld and the LLVM tools in version 18.1.3. For `libSceJson2` it gives
the same machine code as the library that was tested on the phone. It suits a library
whose sources use only the C and C++ standard libraries and the game libraries
`libkernel` and `libc`; one that uses Apple frameworks still needs the Mac build.

### Selecting a macOS runner

Both the **iOS libraries** and **RxProbe unsigned IPA** manual workflows offer these standard GitHub-hosted runners:

| Workflow option | Host architecture and profile | iOS target |
| --- | --- | --- |
| `macos-15` (default) | Apple Silicon ARM64 (M1), 3 vCPU, 7 GB RAM | ARM64 |
| `macos-26` | Apple Silicon ARM64 (M1), 3 vCPU, 7 GB RAM | ARM64 |
| `macos-15-intel` | Intel x86-64, 4 vCPU, 14 GB RAM | ARM64 |
| `macos-26-intel` | Intel x86-64, 4 vCPU, 14 GB RAM | ARM64 |

GitHub's current [hosted runner documentation](https://github.com/github/docs/blob/main/data/reusables/actions/supported-github-runners.md) lists all four labels for public and private repositories with these profiles. The [macOS runner images](https://github.com/actions/runner-images/tree/main/images/macos) provide the corresponding Xcode and iOS SDK toolchains. Image contents change over time; each run prints and keys its selected macOS version, Xcode build, iPhoneOS SDK, Clang, CMake and Homebrew build-tool versions.

The workflow dropdown chooses the **build host** only. The host tools and generators are built for the selected runner's native architecture. CMake and Xcode continue to cross-compile the libraries, FFmpeg and RxProbe for iOS ARM64 with an iOS 18.0 deployment target on both Intel and Apple Silicon hosts. The setup step verifies that the selected label agrees with `uname -m`, records the active Xcode in `DEVELOPER_DIR`, and exports the fixed iOS target settings.

To select a runner, open **Actions**, choose either manual workflow, select the branch, and use **Run workflow**. Choose an option in **GitHub-hosted macOS runner**; `macos-15` remains selected by default and preserves the existing runner choice. All existing iOS library inputs, artifact names and packaging steps remain available. The unsigned RxProbe artifact keeps its existing name and retention period.

The caches are separated by runner label and host architecture. Their toolchain fingerprint includes the macOS image build, Xcode and iOS SDK, Clang, CMake and installed Homebrew build-tool versions; dependency fingerprints include recursive submodule revisions and the FFmpeg patch, build recipe, triplet and packaging script. A cache created with a different SDK, compiler, runner architecture or dependency revision will not be reused.

The workflows do not configure concurrency groups, so starting another manual run will not supersede a pending run or cancel an active run through a same-ref concurrency policy. Multiple runs may consume separate hosted runners at the same time. Bitrise remains absent from these dropdowns until its personal-account runner security prerequisites and pool configuration are verified.

The workflow definitions and runner labels can be checked locally, but this Linux development environment cannot verify an actual macOS/Xcode build. Select each requested runner in a user-initiated `workflow_dispatch` run to establish its end-to-end build support.

FFmpeg comes from the same vcpkg recipe as the desktop packages (`3rdparty/ffmpeg-core/ffmpeg.patch`), at the vcpkg commit that patch was made for, built with the `arm64-ios-release` triplet in `tools/ios/triplets`. The first run builds it (about half an hour); later runs take it from the cache.

### Alternative macOS runner providers

GitHub remains the source repository and management platform. Existing manual
GitHub-hosted workflows, their four runner choices and defaults, unsigned IPA
packaging, artifact names, and security controls are unchanged. Codemagic is
the primary alternative provider; Bitrise Build Hub is on hold pending the
user's support response. WarpBuild's investigation is discontinued because it
does not support personal GitHub accounts.

#### Codemagic: primary alternative build provider

The user reports that a personal Codemagic account is connected to both
`icbto09/RecompileX` and `Test_Madeira-PATCHED`. The root-level
[`codemagic.yaml`](../../codemagic.yaml) defines independent workflows named
**RxProbe unsigned IPA** and **RecompileX iOS libraries**. Both use the free
personal-plan `mac_mini_m2` Apple Silicon instance, stable Xcode 26.6, and a
fixed iOS ARM64 target with deployment target 18.0. The libraries workflow
limits Ninja/host-tool parallelism to three jobs and caches ccache, the
architecture/toolchain-specific FFmpeg package, and its vcpkg work tree.
FFmpeg reuse checks a fingerprint of the submodule revision, build inputs,
Xcode, SDK and Clang before using a cached package.

Neither workflow defines `triggering` or `publishing` sections. They are
available for manual **Start new build** runs only; their preflight also
requires a dashboard/API manual trigger, the selected main revision to match
the current public `origin/main` head, the connected repository slug and the
expected M2/Xcode environment. The guard fails before submodule, dependency or
build steps when these conditions do not match. No signing configuration,
Apple credentials, game data or extra application framework is used.

`tools/ios/build-rx-probe.sh` runs portable strict-warning tests and individual
shell/Python checks before configuring CMake for ARM64/iOS 18.0. It captures
`xcodebuild -showBuildSettings` separately for RxProbe and RxReference and
validates the combined effective Release settings before compiling. The check includes target
architecture, iPhoneOS SDK, deployment target, disabled signing, ARC, generated
Info.plist, Objective-C runtime linkage, UIKit/Foundation/
UniformTypeIdentifiers/CoreGraphics and zlib link flags, RxReference install
name and app framework runpath. Xcode exit status remains authoritative; the
duplicate `-lobjc` warning is advisory if linking succeeds.

After compilation, `app_provenance.py` records the clean source revision,
Xcode/SDK versions and every app file's size, hash and mode plus the directory
layout. `package-rx-probe-app.sh` rechecks that inventory, builds separate
candidate IPA/ZIP/manifest files, validates Mach-O platform/version/install
names/dependencies/signature state, app/framework metadata and layout, ZIP
directory and file equivalence, executable permissions, archive safety, and
byte-for-byte IPA preservation. It promotes outputs only after all checks pass.
Failures retain the compiled `.app`, logs and `unvalidated-candidate.*` files;
the failure diagnostics are labeled separately from validated IPA/ZIP/manifest
deliverables. Codemagic and GitHub Actions expose the successful deliverables
and retain the build/provenance diagnostics.

If packaging fails after compilation, retry from the retained application
without rebuilding. Run this from the repository root after confirming the
app provenance file belongs to that `.app`:

```bash
bash tools/ios/package-rx-probe-app.sh \
  "$PWD/build-rx-probe/Release-iphoneos/RxProbe.app" \
  "$PWD/RxProbe-recovered.ipa" \
  "$PWD/build-rx-probe/rxprobe-app-provenance.json" \
  "$PWD/build-rx-probe"
```

The helper refuses to replace existing outputs and does not recompile. It uses
the source/toolchain values recorded in the app provenance and rejects any
changed file, mode or directory before packaging. It uses Apple's `ditto` on
macOS and falls back to `cp -Rp` on WSL/Linux, then applies the same archive,
Mach-O, inventory, permission and provenance checks. Both paths require `zip`
and `unzip`; the portable regression exercises the `cp` fallback.

### Recover a compiled app without rebuilding

After app compilation, each provider collects a separate
`RxProbe-compiled-recovery-not-installable.tar.gz` archive containing the `.app` directory
tree and `rxprobe-app-provenance.json`. GitHub labels the artifact
`RxProbe-compiled-app-recovery-not-installable`; on Codemagic, use the archive
with that filename. It is a recovery input, never an installable IPA. Its
extractor preserves POSIX file and directory modes, verifies every app file
against the source/toolchain-bound provenance, and rejects traversal,
symlinks, special files, duplicates and oversized input.

From a clean repository checkout with the RxProbe tools, verify and extract
the downloaded archive. Python archive verification/extraction and the
package-only retry are portable to WSL/Linux with `cp`, `zip` and `unzip`;
macOS uses Apple's `ditto` for the application copy.

```bash
RECOVERY_ARCHIVE="/path/to/RxProbe-compiled-recovery-not-installable.tar.gz"
RECOVERED="$PWD/rxprobe-recovered"
python3 tools/ios/probe/recovery_archive.py --verify --archive "$RECOVERY_ARCHIVE"
python3 tools/ios/probe/recovery_archive.py --extract \
  --archive "$RECOVERY_ARCHIVE" --destination "$RECOVERED"
python3 tools/ios/probe/app_provenance.py --verify \
  --app "$RECOVERED/RxProbe.app" \
  --metadata "$RECOVERED/rxprobe-app-provenance.json" --print-fields
```

The `--print-fields` output begins with the **compiled app's source revision**.
Keep it for provenance, but run the package helper from the current published
verifier-fix checkout, not from that older compiled-source revision. The
helper reads and preserves the source/toolchain fields in the verified app
metadata, while the current checkout supplies the corrected flat-resource
verifier. Use new output names; only the package helper's verified IPA, ZIP
and manifest are validated deliverables.

```bash
BUILD_SOURCE_REVISION=$(python3 tools/ios/probe/app_provenance.py --verify \
  --app "$RECOVERED/RxProbe.app" \
  --metadata "$RECOVERED/rxprobe-app-provenance.json" --print-fields | cut -f1)
bash tools/ios/package-rx-probe-app.sh \
  "$RECOVERED/RxProbe.app" "$PWD/RxProbe-recovered.ipa" \
  "$RECOVERED/rxprobe-app-provenance.json" "$PWD/rxprobe-package-work"
printf 'Preserved compiled source revision: %s\n' "$BUILD_SOURCE_REVISION"
```

The archive itself and the extracted candidate are not installable. Do not
import them into LiveContainer; import only the IPA/ZIP produced after package
validation succeeds. Local fixtures confirm archive round-trip and package-
only verification with both the `ditto` path and portable copy fallback.
Actual macOS metadata preservation and provider artifact collection still
require Apple-target evidence.

For future unsigned IPA workflows on supported providers, call this shared
helper and expose both the original IPA and matching ZIP as downloadable artifacts.
On iPhone, download the ZIP in Safari and extract the IPA; opening the IPA URL
directly may invoke iOS app installation instead of saving the file. The iOS
libraries workflow recursively initializes submodules and reuses the existing
host-tool and FFmpeg build scripts before configuring CMake/Ninja for iOS
ARM64. The provider-neutral `tools/ios/fetch-moltenvk.sh`,
`tools/ios/build-codemagic-player.sh` and `tools/ios/package-player.sh` now
perform the same player build and packaging steps on Codemagic and GitHub.
The package script checks that PRX libraries, the runtime and MoltenVK are
present before packaging. It calls `tools/ios/package-unsigned-ipa.sh`, which
validates the ZIP and compares the enclosed IPA byte-for-byte with the source.
The workflow exposes the existing PRX/runtime outputs, both player artifacts,
configuration/build logs and the build summary as downloadable artifacts.

The user reports that Codemagic reduced its free monthly macOS allowance from
500 to 250 minutes. Treat 250 as the current budget and verify the account's
remaining balance and billing state before proposing a provider run. The YAML
schema permits at most 120 minutes per build; the libraries workflow uses this
maximum and RxProbe is capped at 30 minutes. Codemagic's Xcode 26.6 image page lists Xcode 26.6 (build 17F113),
iOS 26.5, and an 8-core M2 with 12 GB RAM; its generic pricing table lists 8 GB for M2, so the workflow uses
conservative parallelism. The target build requires Apple's LLVM/Clang shipped
with Xcode; inspection found no iOS-target `find_package(LLVM)` requirement,
so Homebrew LLVM is not installed unnecessarily.

The user reports that the latest authorized RxProbe build compiled
Objective-C++ and linked `RxReference`, then failed at the final app link with
unresolved `CGRectGetMidX` and `CGRectGetMidY`. CMake explicitly links
CoreGraphics and retains Xcode's default Objective-C runtime linkage. A
duplicate `-lobjc` warning is recorded as advisory; a failed link remains
fatal. The workflow validates effective target-scoped Release settings before
compilation, keeps app/build metadata and stage logs on failure, and labels
candidate files separately from validated deliverables. The app-only package
helper can recover an already-built app after checking its source-bound hash
and mode inventory. Portable Linux checks have passed, but Apple Xcode
settings, link behavior and a real iOS app/IPA layout still require a single
manual RxProbe validation after independent review and explicit authorization.

The previous successful RxProbe build's direct IPA download caused Safari on
iPhone to invoke the installer. Both Codemagic workflows use the shared
player/IPA packaging helpers. For any future integrated RecompileX development build, use **RxProbe with
on-device toolchain** (`rxprobe-toolchain-ipa`) from the Codemagic RecompileX
app, branch **main**, after independent review and the user's manual dispatch.
This full target is required to keep the accepted converter and update actions
alongside the PKG inspector; do not substitute `rxprobe-unsigned-ipa`. Download
`RxProbe-unsigned.zip` on iPhone and extract the enclosed IPA;
`RxProbe-unsigned.ipa` and `RxProbe-unsigned-manifest.json` are separate
artifacts. The **RecompileX iOS libraries**
(`recompilex-ios-libraries`) workflow builds the libraries, runtime and
`RxPlayer`, then publishes `RxPlayer-unsigned.ipa` and
`RxPlayer-unsigned.zip` together with the PRX libraries and logs. This update
does not start a build.

#### Bitrise Build Hub: on hold

The prior security audit remains documented in
[Development status](DEVELOPMENT_STATUS.md). The user is awaiting a Bitrise
support response. Do not implement or enable Bitrise runners until the user
provides further instructions. WarpBuild integration work is discontinued.

#### Toolchain and architecture

The Codemagic image selects Xcode explicitly and installs Homebrew CMake, Ninja,
ccache and pkg-config where needed. Xcode supplies `xcodebuild`, `xcrun`, the
iPhoneOS SDK and Apple Clang. The library workflow builds host generators on
the M2 host, then CMake/Xcode target iOS ARM64 independently of host CPU
discovery. The existing GitHub runner preflight remains GitHub-specific and
continues to own the GitHub output/environment protocol; Codemagic uses a
provider-neutral context verifier instead. The shared host-tools script now
accepts `IOS_BUILD_JOBS` so memory use can be bounded on smaller machines.

The Codemagic file intentionally has no automatic events, schedule, publishing
or signing section. The manual workflow names are separate from the GitHub
Actions workflows; their artifacts remain available in their respective
providers. See [Codemagic YAML setup](https://docs.codemagic.io/yaml-basic-configuration/yaml-getting-started/),
[macOS/Xcode images](https://docs.codemagic.io/specs/versions-macos/),
[pricing](https://docs.codemagic.io/billing/pricing/),
[environment variables](https://docs.codemagic.io/yaml-basic-configuration/environment-variables/),
and [local YAML validation](https://docs.codemagic.io/knowledge-base/validate-yaml/).

Official references for the completed Bitrise audit remain in the status file;
there is no active Bitrise implementation task while the support response is
pending.

### What the iOS configuration changes

| Change | Why |
| --- | --- |
| `CMAKE_SYSTEM_NAME=iOS` skips the x86-64 lock on Apple hosts | The desktop Mac build is x86-64 only, because the game code it runs is x86-64 under Rosetta |
| `cmake/HostTools.cmake` imports the generators from `ANYPS5_HOST_TOOLS_DIR` in any cross build | Generators built for the target cannot run on the build machine |
| `nid_patcher`, `glslang` and the SQLite tools come from there | Same reason |
| Mach-O NID patching rounds `__LINKEDIT` to 16 KiB pages for ARM64 images | ARM64 Mach-O segments are 16 KiB aligned; x86-64 ones 4 KiB |
| Libraries are linked with `-no_adhoc_codesign` | The ARM64 linker signs every image, and the NID patcher cannot grow a signed image; the app is signed when it is packaged |
| No mimalloc on iOS | Its macOS mode replaces the system allocator through interposing and a restart with `DYLD_INSERT_LIBRARIES`, neither of which iOS allows |
| No libusb on iOS | It needs IOKit, which iOS apps cannot use; `libSceUsbd` needs another answer |
| The relinker and the library oracle are not built | They are tools that run on the Mac, not on the phone |
| `cmake/IosDarwinHeaders.cmake` copies `mach/mach_vm.h`, `libproc.h`, `sys/proc_info.h`, `net/route.h`, `net/if_media.h`, `netinet/tcp_fsm.h` and `sys/random.h` from the macOS SDK into the build | The iOS SDK leaves these out (or stubs `mach_vm.h` with an error) although the iPhone runs the same XNU kernel and exports what they declare |
| pixman builds its SSE2 and SSSE3 code only on x86-64; libusb builds its null backend on iOS | There is no SSE on ARM64, and no USB access for apps |
| `ANYPS5_RX_BRIDGES` (on by default) generates `rx_bridges/<library>/Bridges.cpp` for every library and links `rx_runtime` as a shared library ([RECOMPILER.md](RECOMPILER.md#bridges-for-anyps5s-libraries)) | Recompiled game code calls the libraries by the x86-64 convention, and each bridge converts one export's arguments and result; the probe that classifies structs compiles the headers for `x86_64-apple-macos`, so the macOS SDK must be installed, as it is with Xcode |

### What to expect from the first build

Most of the code is portable C++ and should build as it is. The failures fall into a few kinds:

- **Host code with x86 instructions or intrinsics** that has a portable or ARM64 equivalent: SIMD string and memory routines (`libc/src/Strings.cpp`, `libSceLibcInternal/VectorAlgorithms.cpp`), time stamps (`rdtsc`), spin-wait hints (`pause`), host CPU queries (`libkernel/System/src/HostCpu.cpp`), the AGC driver's guest memory helpers. These are fixed one by one.
- **Code that works on the guest CPU's state**: x87 and MXCSR control words, guest TLS through `fs`, thread and fiber start trampolines, user contexts, `setjmp`/`longjmp`, exception unwinding through guest frames, and the export forwarders of `libSceLibreSsl3` and `libSceNKWebKit`. Natively the game's code and these libraries share one x86-64 CPU. On the iPhone the game's registers live in the recompiler's context structure, so these places become calls into the recompiler runtime. They are designed together with stage 2.
- **macOS-only APIs** that iOS lacks or restricts: process restart and `execv`, AppKit, parts of the Mach VM interface. Each gets an iOS path.
- **Libraries with no iOS counterpart** (USB): they get a stub that reports the device as absent through `NotImplemented_nid_no_patch`.


### Where the port stands

All 414 libraries build for iOS ARM64 and are NID-patched, with no failed steps, on the `ios-libs` workflow's macOS runner.

libc and libkernel no longer depend on running on an x86-64 CPU, and neither do `libSceLibcInternal`, `libSceFiber`, `libSceAudio3d` and `libSceAudioPropagation`:

- The guest's MXCSR, x87 control word and flags are read and written through `GuestCpu.hpp`, which on ARM64 goes to the calling thread's recompiler context.
- `long double` is the host `double` on Apple ARM64 (`GuestLongDouble.hpp` converts the guest's 80-bit values), as decided for the first games.
- The variadic exports receive the guest's System V `va_list` through the recompiler's bridges; `HostVaList.hpp` keeps native callers on x86-64 working as before.
- `PortableSse.hpp` gives `VectorAlgorithms.cpp` the 38 SSE intrinsics it uses with x86 results, checked against the real instructions.
- Guest threads start through `rx::CallGuest` on ARM64.
- `setjmp`, `longjmp` and `sigsetjmp` called directly from recompiled code are translated inline ([RECOMPILER](RECOMPILER.md#setjmp-and-longjmp)); called any other way, and user contexts and fiber switching, they stop with `NotImplemented` on ARM64 until the recompiler handles more non-local control flow. Their exact limits are in the debt files of each library.

These were checked by compiling every source file of these libraries for ARM64 on Linux and by comparing each replacement with the x86 instruction it stands for. The Apple-specific paths are checked by the iOS build.

## Stage 3: the player app

The player is one iOS app, `RxPlayer`, that runs a recompiled game. It holds no game content. The **iOS libraries** workflow builds it when its *player* input is on, and the Codemagic **RecompileX iOS libraries** workflow builds it on every manual run. Both upload `RxPlayer-unsigned.ipa` and the byte-for-byte verified `RxPlayer-unsigned.zip` with the libraries:

- `Payload/RxPlayer.app/RxPlayer`, built from `core/recompiler/player/Player.mm`.
- `Frameworks/`: the 414 libraries, `librx_runtime.dylib` and MoltenVK (`libMoltenVK.dylib`, from the MoltenVK release named in the workflow) as the Vulkan driver.

The base player contains no game. A converted game is added outside GitHub, by RxProbe on the iPhone or by `tools/ios/convert_game.py` on a PC, and LiveContainer (or another signer) signs the app when it is installed.

### Game library

One player holds every converted game. A player that can show a library carries `RecompileXLibrary.json` (`{"format":1}`) at the app root; `package-player.sh` checks that the built player has it. In such a player each game is two members:

- `Frameworks/Game-<title ID>.dylib`, the game's library (title IDs are 1 to 16 characters from `A`–`Z` and `0`–`9`);
- `RxGame-<title ID>.json` at the app root, with `titleId`, `title` (the default language's `titleName` from `sce_sys/param.json`) and `library`.

A converter adds or replaces the converted title's two members and keeps every other member of the chosen base IPA, so converting onto the previous player keeps its games, and converting a title again replaces it in place. A legacy `Frameworks/Game.dylib` is kept too. A base without the marker, or a title ID outside the rule, gets the single-game layout (`Frameworks/Game.dylib`), so older players and the PC converter's existing artifacts behave as before. Other games' libraries are never link inputs: `InspectBase` reports them in `games` and leaves them out of `frameworks`.

RxProbe embeds the new player as `PlayerUpdate.zip` (the `RxPlayer` executable and the marker), built from `core/recompiler/player/Player.mm` by the `RxPlayerUpdate` target. It is a ZIP so that LiveContainer, which signs the Mach-O files of an app it installs, cannot sign or change the player inside RxProbe. **7. Convert Game** passes it to `PackageGame`, which extracts it into the transaction's private folder, requires exactly those two entries and an unsigned `MH_EXECUTE`, and swaps in the executable and the marker. The base's `Info.plist`, icons and libraries are kept, so a player IPA made before the library (for example the P0 game IPA) becomes a library without rebuilding the 416 libraries. `verify_artifacts.py` checks the embedded update of each RxProbe build: the two entries, an executable unsigned arm64 `MH_EXECUTE` for iOS 18.0 linked against the build's SDK, and UIKit, Foundation and QuartzCore.

On Linux, linking Dreaming Sarah's objects against the real base with the update gave `Frameworks/Game-PPSA02929.dylib` byte-identical to the legacy link (`a8e37a32…34af`) and kept every member of the base, its `Info.plist` included; using that output as the next base for the same title reproduced the same IPA, and the legacy path still reproduces IPA `85a2c1df…7821`.

### When the player opens

1. It shows the **game library**: every `Game-<title ID>.dylib`, with the title and `sce_sys/icon0.png` of its data folder, and a legacy `Game.dylib` with `Documents/app0` (hidden when the library also holds that title). A row without data says to add the game's folder to Documents. **Settings** has *Show diagnostics in games*, stored in `NSUserDefaults` as `RXShowDiagnostics`, and *Draw on more cores* (`RXDrawOnMoreCores`, on by default), which sets `APS5_DRAW_PIPELINE=1`, `APS5_PIPELINED_DRAWS=96`, `APS5_PIPELINE_DISPATCH=1` and `APS5_PIPELINE_DISPATCH_MISSES=1` for the next game that starts. *Faster graphics passes* (`RXFasterGraphicsPasses`, on by default) sets `RX_LIST_GPU_BUFFERS=1` when it is off. *Hold the display at its maximum rate* (`RXHoldDisplayRate`, on by default) runs a display link that asks for the screen's highest refresh rate; the log shows the rate every 30 seconds. *Faster shader math* (`RXFasterShaderMath`, off by default) sets `APS5_HOST_SHADER_MATH=1` (see [Host shader math](ARCHITECTURE.md#host-shader-math)). These shaders have a folder of their own in the shader cache, and `APS5_SHADER_CACHE_NO_PRUNE=1` keeps the others. While a game waits longer than three seconds for a shader pipeline, a note at the bottom of the screen shows how long. When the shaders of earlier runs take longer than six seconds at the start, the note counts them.
2. It finds each game's data in `Documents`: a top-level folder or a folder one level down whose `sce_sys/param.json` has the title ID, or `Documents/RecompileX/<title ID>/app0`. `Documents/app0` wins for its title, so existing installs keep working.
3. Choosing a game sets the game root: `Documents` when the data is `Documents/app0` (so Dreaming Sarah keeps the saves it already has under `Documents/_sd`), otherwise `Documents/RecompileX/<title ID>`, where `app0` is a relative link to the data folder. Each game therefore has its own `_sd`, `run/data` and `run/download0`.
4. It writes everything the game and the libraries print to `Documents/player.log` (the logs of the three runs before move to `player-previous.log`, `player-previous-2.log` and `player-previous-3.log`), points `ANYPS5_VULKAN_LIBRARY` and `SDL_VULKAN_LIBRARY` at the bundled MoltenVK, makes the game root the working folder, so `/app0` is `<root>/app0`, and loads the game's library.
5. It starts the guest with `Aps5StartGuest_nid_no_patch`, which runs the game on its own thread while the main thread serves the run loop that UIKit and SDL need. The game thread enters the guest's entry point through `EnterGuestMainStack_nid_no_patch`, which on Apple with `APS5_RX_GUEST` gives the guest an 8 MiB stack.

A **three-finger tap** on the game opens the in-game menu: *Display*, *Show/Hide diagnostics*, *Quit to library* and *Resume*.

*Display* offers Fit (the AGC driver's letterboxed picture, unchanged), Fill (scaled evenly until the bars are gone, cropping the overflow), Stretch (scaled separately across and down to fill the window) and Zoom (100–300% in 10% steps, starting from the current scale). The player applies it as a transform of SDL's Metal view. SDL2 makes that view the game window's root view (SDL_uikitmetalview replaces the view controller's view), so the player scales it within its superview, the window: it gives the view the window's bounds and centre, turns off its autoresizing, sets the scale from `core/recompiler/player/DisplayMode.hpp`, and has the window clip. The drawable keeps the window's size, so no library or swapchain changes. The player watches the window's bounds and the view's bounds and position, and applies the transform again when UIKit or SDL lays the view out (folding, rotation, scene moves); it only sets values that differ, so its own changes end the loop. The scale assumes the PS5's 16:9 output. The mode and zoom level are kept per title in `NSUserDefaults` (`RXDisplayMode.<title ID>`, `RXDisplayZoom.<title ID>`). `rx_display_mode` tests the scale math on the host. Quitting asks for confirmation, calls `SyncWrittenPaths_nid_no_patch` and ends the process; opening RecompileX again shows the library. A running guest cannot be unloaded, so there is no return without ending the process.

The **diagnostics overlay** is a small window above the game that ignores touches and updates twice a second: frames per second (counted from `-[CAMetalLayer nextDrawable]`), CPU use of the process (sum of its threads), memory (`phys_footprint` and `os_proc_available_memory`), heat (`NSProcessInfo.thermalState`: normal, warm, hot or critical) and battery level and charging state. iOS has no public battery-temperature API.

SDL is built with `SDL_MAIN_HANDLED` on iOS, because the player and not SDL owns `main` and the app delegate.

### Games added as files

Inside LiveContainer, RxProbe also writes each converted game to LiveContainer's global Tweaks folder as `RecompileX-Game-<title ID>.dylib.disabled`, with `RecompileX-Game-<title ID>.json`. `InstallGameFile` checks it like a packaged library, copies it beside the target under a temporary name, compares the copy's SHA-256 and renames both files into place. TweakLoader skips `.disabled` names, so the game is loaded only by the player, and the Tweaks tab shows it as a switched-off tweak. LiveContainer does not sign switched-off tweaks when an app opens: on December 19, 2026 a file-added game failed `dlopen` with "missing code signature" after RecompileX was opened from the app list, and loaded after the user tapped the Tweaks tab's signing button. RxProbe's message and the player's load error tell the user to do that. The player lists these games before the packaged ones, so a file added later replaces a packaged game with the same title ID. Game libraries carry `@loader_path` and `@executable_path/Frameworks` as run paths, so one in the Tweaks folder finds the player's libraries. LiveContainer re-signs an installed app only when its main executable's signature is invalid, so a library placed inside the player needs **Force Sign** instead. Outside LiveContainer, the bundle is read-only, so the IPA route stays primary.

RxProbe and the player find that folder with `core/recompiler/player/LiveContainerTweaks.hpp`. LiveContainer sets `LC_GLOBAL_TWEAKS_FOLDER` before an app starts, but TweakLoader reads it and calls `unsetenv` before the app's code runs, so the helper falls back to `LC_HOME_PATH/Documents/Tweaks`, LiveContainer's own Documents folder, which is the global Tweaks folder for private apps in the main LiveContainer. It uses that folder only if it exists. Shared apps keep their Tweaks folder in the app group, which this fallback does not find, so they use the IPA route. `rx_livecontainer_tweaks` tests the lookup on the host.

Conversions keep their compiled files. RxProbe passes `Documents/ConvertCache` as `ConvertOptions::cache`; after each file compiles, the converter copies its object to `<cache>/<title ID>/<key>.o`, where the key is the SHA-256 of the generated source, the compile arguments (work directory replaced by `@`), the generated headers beside it, the embedded rx headers and the LLVM version. The next conversion of that title copies matching objects instead of compiling them, so a cancelled or failed conversion resumes where it stopped and a change that leaves the generated code alone (linking, packaging, the player) recompiles nothing; a change to the shared rx headers recompiles everything. `Image.s` is always assembled. A successful conversion deletes that title's cached objects it did not use. `convert_host` reads the cache folder from `RX_CONVERT_CACHE`.

RxProbe's **8. Update RecompileX** calls `UpdatePlayer`, which packages a chosen RecompileX IPA with no game library and only `PlayerUpdate.zip`'s executable and marker replaced, so a player change reaches an installed library without converting a game.

Swiping a game in the library removes it. A game added as a file, or a packaged game inside LiveContainer, is deleted with its metadata; where the bundle is read-only, the game is hidden under `RXHiddenGames` by library name, size and modification time, so a newer conversion shows again. Removing its files too deletes its data folder and `Documents/RecompileX/<title ID>`.

### Finding out why a game stopped

`tools/ios/stop-report` is a small LiveContainer tweak for bug reports. iOS builds have no crash report of their own, so a memory fault, a trap or the end of the app's memory leaves nothing in `player.log`. When the tweak loads, it sets `APS5_TRACE_MEMORY`, `APS5_TRACE_EXIT` and `APS5_LOG_PIPELINE_BUILD_START` and handles the fatal signals. The game libraries install their own handlers for memory faults and aborts later and pass on what they do not resolve. A report names the signal and thread, the fault address, `pc` and `lr`, and the native call chain as library and offset. It then adds the guest registers, the four words at `rdi`, and the code addresses on the guest stack and in the frame chain, as offsets into the game's module. The guest registers come from the exported `rx::CurrentContext`, so they are those of the last call into a library. A normal exit is reported the same way.

The report ends with what is needed to trace a wrong address: the top of the guest stack, the memory that registers and stack values point to, and the guest code before each caller. It searches the game image for 64 KiB aligned constants from `0x1000000000` up to `0x7000000000`, which iOS keeps unmappable, and lists them. If a register or a value at `rdi` or on the stack is in that range, it also logs where the image holds or builds that value and the code around those places. It does the same for every listed constant that the code loads at most four times, and lists constants one below such an address (the last byte of an area) and negated ones, which range checks use. Such a log holds parts of the game's code: do not attach it to an issue or add it to the repository.

Before the game runs, the tweak lists the libraries the game needs, its imports with the number of their library, and the texts in its code. In a converted game these texts are the instructions without a translation.

A failed shader's source is written as lines `shader part <number> <text>`. Join the texts, decode them as base64 and inflate them as raw deflate (`zlib.decompress(data, -15)` in Python). At most eight sources are written.

`STOP_REPORT_SETTINGS='NAME=value OTHER=value' build.sh <folder>` makes a tweak that also sets these environment variables, for driver switches from [ENVIRONMENT.md](ENVIRONMENT.md) that an app on the phone cannot get otherwise. Values cannot contain spaces.

To find what the compiler accepts, build the tweak with versions of one shader. `shader_trials.py <output> <words>:<name>=<Metal source> ...` packs them, the first being the unchanged source, and `STOP_REPORT_TRIALS=<output> build.sh <folder>` adds them to the tweak. The words, joined with `+`, are `before` (compile it before the game starts), `during` (compile it when the game's own compile of the unchanged source has failed), `fresh` (add a new comment, so that no cache answers) and `use` (the game may get it). For each version the tweak compiles the source, builds a pipeline and logs `shader trial` lines with the time and the memory of the app and the phone. It gives up after 3 minutes before the game and 2.5 minutes during it, even while a version is still compiling. The game then gets the first `use` version that worked. Such a tweak holds parts of the game: do not share it or add it to the repository.

The tweak exports nothing and replaces no function of the game. Before the game starts, it writes over entries in the import tables of the app's libraries. An entry it cannot find is logged as `not redirected` and leaves the game as it is. The tweak:

- redirects `exit`, `_Exit` and `_exit` in every library of the app and in the game, so an exit is logged with its caller;
- redirects `mprotect` in `libc.prx` and logs the result, because `[memory] protect` is logged before the change is made;
- in a thorough build, holds the game's first thread while it compares each page of the app's libraries and of the game library with the SHA-256 list in its signature, and logs how many pages differ and where;
- in a thorough build, then reads one byte from every code page of the game library and logs its progress every 4 MiB. iOS closes an app marked `CS_KILL` as soon as it loads a code page that does not match its signature, without a signal or an exception, so the last of these lines names the 4 MiB with the bad page;
- redirects `pthread_create` in `libkernel.prx`, so it knows the game's first thread, and each thread it creates gets a signal stack;
- redirects `pthread_attr_setstacksize` there and adds 64 MiB to each host stack. This changes how the game runs: compare a run with the tweak against one without it before drawing conclusions about stack use;
- gives the game's threads the user-initiated quality of service;
- measures time in windows of 10 seconds, for 10 minutes: frames shown, batches sent, time each thread waited for the GPU ([`DriverCalls.hpp`](../../tools/ios/stop-report/DriverCalls.hpp)), processor time, the share of the fast cores and the clock rate. In every third window it also samples the 12 busiest threads 100 times a second and lists where they run and wait ([`TimeProfile.hpp`](../../tools/ios/stop-report/TimeProfile.hpp));
- leaves writes to watched memory to the game libraries while the game runs. Only in every third window do they pass through the tweak, which counts them, so the windows show what that detour costs;
- receives the app's Mach exceptions, except breakpoints, which LiveContainer uses, on a thread of its own, logs them and passes them on, so a fault is logged even when the faulting thread has no stack left for a signal handler;
- replaces the Metal device's methods that compile Metal source and create pipelines. It passes every call on and logs those that fail or take over 3 seconds. iOS compiles shaders in a separate process. If that process ends (`XPC_ERROR`), the tweak writes the shader's Metal source to the log and compiles compiles it up to four more times: for size, for size in Metal language 3.2, that with fast math, and unchanged. The next failed shader starts with the setting that worked. This changes how the game runs: a shader compiled with fast math can differ in rare values, and the log names the setting;
- wraps the functions of `libSceAvPlayer` that set up and run a video, through the runtime's table of library functions. It logs their first calls and results. For `sceAvPlayerInitEx` it passes on a copy of the settings in which the game's functions are replaced by callable ones (`rx::IntegerCallbackFor`), because the libraries of Release 3 call them at guest addresses;
- wraps `sceAcm_Panner`, `sceAcmBatchStartBuffers` and `sceAcm_ConvReverb_SharedInput`, and logs the arguments, the parameter and gain blocks and the first samples of a few calls that carry sound. The library does not run these jobs yet, and their format is not documented;
- lets the installed `libSceAudioOut.prx` open several sound streams: when the first one opens, it clears `OnlyHasDefaultOutputDevice` in SDL's audio driver. Newer libraries build SDL with [`cmake/PatchSdlCoreAudio.cmake`](../../cmake/PatchSdlCoreAudio.cmake), which does the same;
- with `STOP_REPORT_CERTIFICATES=<file>` at build time, writes this list of root certificates to `Documents/rx-certificates.pem` in the app's data and sets `SSL_CERT_FILE`. iOS has no list that an app can read. A packaged player carries the list of the Mac that built it as `TrustedRoots.pem`;
- measures `half` arithmetic on the phone with a small Metal program: 16,384 rows of additions, multiplications, fused multiply-adds and conversions, compared with exact results. If all agree, it tells the driver that 16-bit floats keep denormals, which MoltenVK does not report, through the `dlsym` import of `libSceAgcDriver.prx`. The driver then uses its native f16 path. Newer libraries measure this themselves (see [ARCHITECTURE.md](ARCHITECTURE.md#native-f16-arithmetic-on-moltenvk));
- runs a small Metal program in 256 groups of 64 threads and checks that each group consists of two SIMD groups of 32 threads. If so, it tells the driver that compute programs can rely on that width, and the driver uses one lane per invocation for wave64 programs ([`WaveGroups.hpp`](../../tools/ios/stop-report/WaveGroups.hpp)). Newer libraries measure this themselves (see [ARCHITECTURE.md](ARCHITECTURE.md#wave64-compute-on-moltenvk));
- keeps the Metal source of a shader whose compiler ended, as `Documents/rx-shader-<n>.metal` in the app's data (at most eight), and compiles these at the next start before the game takes the memory. iOS then has them in its cache;
- starts a thread that logs the memory in use, the memory iOS still allows, the stack the game's first thread has used and where that thread is. It logs every second, then every 5 seconds, for up to 10 minutes. In a thorough build it first samples that thread without pause for 4 seconds, or 20,000 lines, and logs a line whenever the guest return address or the running library changes. It also logs the guest code around each new return address, 512 bytes at a time and up to 1,000 times, because the game's code is not available to whoever reads the report.

If the log ends without any report, something outside the app closed it. iOS usually files a report in Analytics Data then, but not always: of two identical PRAGMATA aborts on 24 December 2026, it filed only the first.

`tools/ios/stop-report/build.sh <folder>` builds `RecompileX-StopReport.dylib` on Linux with clang and lld 18, without an iOS SDK, like the game libraries of `convert_game.py`. `STOP_REPORT_THOROUGH=1` makes the thorough build, for a stop that leaves no report; it delays the start by several seconds and writes megabytes. `tools/ios/stop-report/test.sh` checks the report on the host. To use it, import the library in LiveContainer's Tweaks tab, tap the signing button and start the game. Switch it off afterwards: it loads into every app, and the memory log slows games down.

### Converting a game on a PC

Until the player can convert games itself, `tools/ios/convert_game.py` makes a game's library on a Linux PC (or Windows with WSL). It never uses GitHub, so the game stays on the PC. It needs `clang-18`, `lld-18`, `llvm-18`, `g++`, `cmake`, `ninja-build`, `python3` and `zip`, a clone of this repository with the `3rdparty/zydis` submodule, and the unzipped `ios-libs` artifact:

```
python3 tools/ios/convert_game.py --game <folder with eboot.bin> --libs <unzipped artifact> --out <output folder>
```

It unwraps `eboot.bin` (an already decrypted container), relinks it, recompiles it to C++, compiles that for iOS ARM64 and links `<title ID>.dylib` against the artifact's libraries. If the artifact has `RxPlayer-unsigned.ipa`, it also packages the game: into the game library as `RecompileX-Player.ipa` when the player has `RecompileXLibrary.json`, otherwise as `<title ID>.ipa` with the library added as `Frameworks/Game.dylib`. `--player <ipa>` adds the game to a player IPA made before instead, keeping its games. `tools/ios/tests/test_convert_game_package.py` covers both layouts. A second run with the same recompiler skips the files that did not change. The generated C++ is compiled without system headers (`-nostdinc -nostdinc++ -DRX_FREESTANDING`), so no iOS SDK is needed off a Mac; `g++` is only for building the tools. Keep the game directory local; do not upload it to GitHub or Codemagic.

## Decisions

- **`long double`.** The guest's `long double` is the x87 80-bit format; on Apple ARM64 `long double` is the 64-bit `double`. For now the iOS build converts guest 80-bit values to and from `double`, so `long double` arithmetic and conversions lose precision beyond 53 bits. Exact 80-bit arithmetic in software (for example Berkeley SoftFloat's `extF80`) replaces it if a game needs it.

## Game files

Game files never go into the repository, a workflow or an artifact. They stay on the device or the Mac that converts them.
