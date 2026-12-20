# Development tasks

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

This is a permanent gate for Codemagic, Bitrise, GitHub Actions and any other
provider. Do not upload game files, device logs, SDK resources or credentials.

## Authorized Git recovery

If standard Git transport fails at the managed proxy, use the sandbox's
authorized elevated read-only fetch, requesting tool approval when prompted:
`git fetch origin main`. Inspect HEAD, remotes, status and ancestry first; then
fast-forward only if local work is an ancestor of fetched `origin/main`. Never
reset or discard unique commits or edits to recover repository access.

## Current tasks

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

  This initial gameplay milestone was previously identified as the next P0
  for fully offline on-device recompilation; that remains the overall
  acceptance goal, with Phase E package ingestion now the current P0 work.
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
- **Current P0 — Phase E native PS5 PKG ingestion; CNT structural correction physically accepted.** On-screen touch controls remain deferred. Keep the existing `7. Convert Game` folder route intact. The native C++ inspector recognizes FIH/LIH/CNT by contents, checks bounded 64-bit ranges, and reports public header metadata readability, counts of protected entries among successfully parsed records, complete table validation, aggregate metadata status and payload status separately. It retains the source descriptor, validates identity, serializes conflicting operations, supports cancellation, and uses coordinated Files access with balanced security scope. The native extractor accepts named, unprotected entries only from an accessible standalone CNT; it never reads finalized PKG PFS payloads. RxProbe now exposes that API as `Extract Plaintext CNT`, writes a non-overwriting UUID-named directory under file-shared Documents, supports bounded progress/cancellation, and reports directory structure and preliminary eboot-candidate eligibility separately from full conversion readiness. An eligible extracted directory can be selected by the unchanged `7. Convert Game` folder route, which still performs its authoritative full SELF and conversion checks. Signature mode alone is not proof of encryption. The documented `0x0100` Metas record is structural only when unprotected and its range exactly matches the complete `count × 0x20` entry table at the header offset; it is never extracted as a file. Duplicate descriptors, incorrect offsets or sizes, partial matches and all other entry-table intersections remain rejected. On December 20, 2026 the user physically inspected both original local PRAGMATA packages with the corrected full-toolchain inspector: base 28/28 records, version `01.200.000`; DLC 15/15 records, version `01.000.000`. Both reports say public metadata is readable, the packages are protected, and PFS payload layout is unsupported with nothing extracted. The structural correction is accepted on-device, but complete protected metadata access, authenticity, payload extraction, conversion readiness and gameplay are not established. Available-memory readings are point samples, not peak measurements. The original synthetic unprotected CNT fixture is exercised end to end: recognition, complete six-record table validation, extraction with 4 KiB streaming chunks, manifest SHA-256 checks, unchanged source, and candidate folder validation with full readiness still false. The extraction regression rejects malformed tables and protected entries before publication. The earlier baseline had 260 tests (248 passed, 12 existing skips); the current full run has 264 tests (252 passed, 12 existing skips), including 57 dedicated PKG cases. GCC strict conversion-warning checks passed. The previous 56-case PKG suite passed ASan/UBSan with LeakSanitizer disabled; the added regression exercises Python fixture regeneration. The user reports that the integrated Objective-C++ app compiled and linked under Xcode 26.6 / SDK 26.5; final artifact verification failed on the flat resource path, as documented in the adjacent self-test task. The latest CMake/native/verifier corrections have not been Apple-compiled and the physical self-test remains pending. Try source-bound package-only recovery before considering another build. The preliminary 64 KiB SELF/x86-64 check remains candidate-only; `UnwrapSelf` is authoritative in the existing conversion path, whose memory still depends on executable size. Every future integrated RecompileX development build must use Codemagic `rxprobe-toolchain-ipa` (“RxProbe with on-device toolchain”), preserving `7. Convert Game`, `8. Update RecompileX`, native LLVM/Clang/LLD, resumable cache, PlayerUpdate.zip, game library, LiveContainer, file-game installation, display/diagnostic behavior and runtime fixes alongside Inspect PS5 PKG. `rxprobe-unsigned-ipa` is not the integrated development target. The user will manually dispatch after independent review; do not dispatch it here. Continue to prohibit decryption, key acquisition, DRM bypass, title-specific exceptions and Python/.NET runtime dependencies.
- **RxProbe self-contained offline plaintext extraction self-test (implemented; physical test pending).** The `rxprobe-toolchain-ipa` target generates and embeds the original synthetic CNT and digest manifest. Native **Test Plaintext Extraction** works without Files selection, internet or user-folder writes; it checks six CNT records, four extracted SHA-256 values, source integrity and basic directory structure, reports preliminary candidacy separately from full conversion readiness, supports cancellation and cleans private output. **Inspect PS5 PKG**, **Extract Plaintext CNT**, **7. Convert Game**, **8. Update RecompileX** and the full toolchain app remain present. The user reports that the integrated app compiled and linked with Xcode 26.6 / SDK 26.5, but final artifact verification failed because Xcode placed the resources at the app root and the verifier expected `Resources/`. The corrected CMake, bundle lookup and verifier now use the actual flat layout, with regression coverage for missing, modified and permission-mismatched resources and incremental fixture regeneration. The retained source-bound recovery archive was unavailable here. Try package-only recovery before considering another manual integrated build; the physical self-test has not been run.
- **RxProbe resource-verification correction (Apple compile succeeded; final artifact verifier mismatch).** The user manually ran `rxprobe-toolchain-ipa` at source `78c34a8226001d140482bd49d388660ef2d8ca08`; Xcode 26.6 / iPhoneOS SDK 26.5 compiled and linked ARM64 and reported `BUILD SUCCEEDED`. The app provenance and non-installable app-recovery archive were reported verified, but final packaging stopped because Apple placed the two generated resources directly at the `RxProbe.app` root while the verifier expected `Resources/`. The user reports IPA CRC success and expected embedded resource sizes and hashes; the artifact was not fully verified and the on-device extraction self-test was not physically run. CMake, `NSBundle` lookup and the strict verifier now use the actual flat layout; tests cover missing, modified, permission-mismatched resources and exact flat IPA paths. CMake fixture regeneration explicitly replaces its own existing generated outputs while ordinary generator use still refuses overwrite. Package-only recovery can avoid another compilation if the retained recovery archive is available and its source-bound app provenance passes; it was not available in this workspace, so recovery is not confirmed. Use the corrected package helper from WSL/Linux (`cp -Rp`, `zip`, `unzip`) or macOS (`ditto`, `zip`, `unzip`); both paths run the same full validation. Do not call the compiled app or user-reported ZIP a validated deliverable. Do not start another build unless the retained archive cannot be retrieved or package-only verification fails; keep the compiled source revision distinct from the verifier-fix commit.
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
  the original unsigned IPA is `/mnt/c/Games/converted/PPSA02929.ipa`. Preserve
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
