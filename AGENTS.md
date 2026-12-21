# AGENTS.md

AnyPS5 relinks PS5 executables into native Linux or Windows programs that run against reimplemented system libraries; it is not an emulator. The rules are [CONTRIBUTING.md](CONTRIBUTING.md) and [CONVENTIONS](docs/dev/CONVENTIONS.md); these are the ones agents break. Setup for each coding agent harness, and how agents behave on pull requests, is in [AGENT_HARNESSES](docs/dev/AGENT_HARNESSES.md).

- No comments in code, except `#endif`, namespace ends, and the licence and copyright notice of code adapted from an upstream source (for example ICU or WebRTC). That notice stays verbatim at the top of the file, with a link to the pinned upstream commit. Attribution facts and known gaps still go in `docs/dev/debt/<library>.md`.
- An export you cannot implement calls `NotImplemented_nid_no_patch(__func__)`; never return a made-up success.
- An input on which the console module itself faults or asserts calls `GuestFault_nid_no_patch(__func__)` instead; every use names that input in the pull request or the library's debt entry.
- Implement the function for every input. Never special-case a value, ID or path seen in one title's trace; if the general behaviour is unknown, throw and record it in `docs/dev/debt/<library>.md`.
- New third-party code is a submodule at `3rdparty/<name>`: add its `.gitmodules` entry (`git submodule add <url> 3rdparty/<name>`) and build it from source with CMake. Never `find_package` or copy sources in, except for the system packages `tools/check_conventions.py` allows: `Python3`, `Threads`, `Git` and `LLVM`.
- Known gaps go in `docs/dev/debt/<library>.md`, added, changed or removed through a fragment in `docs/dev/debt/changes/` ([format](docs/dev/TechnicalDebt.md#fragments)); notes, reports and logs go in the pull request. Add no other files.
- Commit subjects and PR titles are Conventional Commits.
- PR body: copy [the template](.github/pull_request_template.md), keep every line, tick every box, and fill `What`, `Tested`, `Depends on` (#N or none), `Fixes` (Fixes #N or none), `Unblocks` (title ID and discussion, or none), `GPUs tested` (AGC, shader recompiler, VideoOut; otherwise n/a) and `AI-assisted` (yes or no).
- Before starting a function run `python3 tools/pr_overlap.py --names <function>`; before pushing run `python3 tools/check_conventions.py`, which compares with `upstream/main` before `origin/main`; before opening run `python3 tools/pr_overlap.py --branch <branch>`.
- Build and test: [BUILD](docs/dev/BUILD.md); a relinker-only change builds with `-DANYPS5_RELINKER_ONLY=ON`.
- A speed claim shows `tools/trace_digest.py` summaries of `main` and of the change from the same machine and scene.
- AGC, shader recompiler and VideoOut changes: run the same focused tests on `main` and the change with `ANYPS5_REQUIRE_VULKAN=1`, `ANYPS5_NO_SHADER_CACHE=1`, `VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation` and `VK_LOADER_DEBUG=layer` using `ctest --test-dir build -R <pattern> -V` from the same machine and GPU. Confirm each log shows the loader inserting the layer (`Insert instance layer "VK_LAYER_KHRONOS_validation"`) and neither contains `was not found but was requested by env var VK_INSTANCE_LAYERS`, then compare the logs and confirm the change adds no new `VUID-` validation errors (`ctest` can report `Passed` when validation errors are logged). Use a validation layer at least as new as the `3rdparty/Vulkan-Headers` submodule (`VK_HEADER_VERSION` 335, i.e. layer 1.4.335 or newer); an older layer does not know the `pNext` structs the driver chains (for example `VK_KHR_shader_fma`) and logs a spurious `VUID-VkDeviceCreateInfo-pNext-pNext` that fails every GPU test.

## Development autonomy

- Complete outstanding authorized development tasks autonomously, from investigation through implementation, regression testing, local validation, documentation, commits and publication.
- Do not stop at individual functions, fixes, tests, commits or intermediate milestones to request approval.
- When multiple independent tasks are available, continue with actionable tasks while another task is blocked.
- Local compilation, local builds, synthetic experiments and local tests are authorized.
- Routine validated commits and fast-forward pushes are authorized with `[skip ci]`, subject to workflow trigger checks.
- Creating and modifying CI workflow definitions is authorized. Executing or dispatching CI workflows requires the user's explicit request.
- **Mandatory remote-build preflight and minute conservation:** before recommending any provider build, run every locally feasible regression/build check; audit platform APIs, framework imports and linker dependencies; review the complete downstream packaging and artifact-delivery path; run strict compiler-warning checks; validate shell/Python; inspect generated build configuration where available; list unresolved platform-specific risks; select and justify the smallest sufficient target and expected build minutes; and obtain independent review plus explicit user authorization. Do not consume provider minutes for a diagnostic build when the same issue can be resolved or tested locally. Never initiate or dispatch a remote build under standing development authorization alone.
- No paid Codemagic build without explicit authorization for that specific run. Linux host success alone is never sufficient to recommend an Apple build; complete an Apple-specific API, SDK, linker and packaging risk review first. Consolidate related corrections, prefer a local Mac mini build, and preserve/reuse source-verified caches and recovery artifacts. State remaining unverified platform risks and the concrete reason a paid run is needed.
- Run `tools/ios/preflight-rxprobe.sh` before the integrated RxProbe/LLVM pipeline on a clean checkout. It runs the portable host suite, strict warnings, package sanitizer suite and (on macOS) a base generated Xcode settings audit before LLVM compilation. A revision-bound stamp may prevent repeating the same host suite later in `build-rx-probe.sh`; it does not replace the full toolchain-target settings or post-link/package verification.
- For RxProbe provider builds, explicitly select Xcode's host `clang++` for portable tests, syntax-check each involved shell script with its own `bash -n` invocation, and validate target-scoped Release values from `xcodebuild -showBuildSettings` before compiling, including the selected iPhoneOS SDK version. Confirm required link dependencies through effective link flags or the RxProbe target's generated Xcode Frameworks build phase; if the Apple project representation cannot be parsed locally, report that uncertainty and retain strict post-link Mach-O dependency checks. Preserve the toolchain's default Objective-C runtime linkage unless authoritative evidence requires changing it. Treat duplicate-library warnings as advisory when the actual linker succeeds; linker errors and nonzero build results remain fatal. Keep unverified package candidates and failure logs clearly separate from validated IPA/ZIP/manifest outputs, and retain source-bound compiled-app metadata plus a separately labeled, non-installable recovery archive for package-only recovery.
- Update `docs/dev/DEVELOPMENT_STATUS.md` at meaningful milestones without treating those updates as stopping points.
- Read `docs/dev/DEVELOPMENT_TASKS.md` and complete all actionable tasks before returning control.

## When to stop

Pause only when:

1. Physical iPhone testing is required and no other actionable development work remains.
2. Additional evidence, credentials or permissions are genuinely required.
3. An irreversible action or major architectural decision outside the agreed scope requires approval.
4. A CI build is necessary for further progress and all other actionable development tasks have been exhausted.

Do not initiate CI builds automatically. Do not upload game files. Do not implement game-specific hacks or bypass mandatory repository checks.

A restriction on CI execution does not restrict implementation or local validation.
