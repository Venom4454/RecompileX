# RecompileX preview, December 23, 2026

> **Draft for the fourth public preview.** Do not publish until the exact tested RxProbe IPA, its build manifest, checksums, and required release assets have been independently verified.

The user created the GitHub draft with the requested title and tag. The
authenticated GitHub API reports it as a prerelease draft targeting
`405ab8039d5a3dbb6d85fa46dbbe037a1bb1ec39`, with an empty release body and
one attached asset. Its API-provided release page is
[the Preview 4 draft](https://github.com/icbto09/RecompileX/releases/tag/untagged-f990437b1e4bb9c2fd7d).
The attached asset is named `RxProbe-CURRENT-unsigned.ipa`, has size
29,046,299 bytes, and GitHub reports digest
`sha256:2ea4b03745aa57b22294eaa36d06e1e1efc28b1effffa7ff98c7caa236dd561a`.
The binary was not downloadable through the available GitHub API tool, so
this server-reported digest does not replace local IPA/archive, provenance,
architecture, toolchain, license or embedded-player verification. A release's
`target_commitish` also does not prove which source revision produced an
uploaded binary. The release body and remaining three standard assets are not
yet present.

Preview 4 — Bigger games, recoverable conversions and native recompilation at scale.

RecompileX can now convert significantly larger PS5 games entirely on your iPhone, recover previously compiled work, pause and resume conversions, and preserve converted games if packaging fails.

This preview marks a major milestone: PRAGMATA completed native ARM64 conversion, linking, packaging and automatic installation into LiveContainer on an iPhone, without uploading the game or using a computer to convert it. Its native library loaded and the guest reached its entry point. Startup then stopped at an unresolved branch target, so PRAGMATA gameplay is not yet confirmed.

> **Early preview.** PRAGMATA was tested on a foldable iPhone with an A20 Pro processor, iOS 27.3 and LiveContainer on December 23, 2026. It appeared as **Ready** in the signed RecompileX game library, then reached its guest entry point. Graphics and gameplay remain untested. Dreaming Sarah and Mortal Kombat: Legacy Kollection have previously demonstrated gameplay.

## Additions

- **Much bigger games can convert:** RecompileX completed native conversion and packaging for PRAGMATA on an iPhone. This demonstrates native recompilation at a substantially larger scale than the earlier tested games.
- **Smarter compilation:** the converter divides large games into manageable parts and adjusts how many parts it compiles at once based on job size and available memory.
- **Improved compiler handling:** unusually large compilation jobs receive more careful scheduling. This reduces avoidable pressure, but does not guarantee that iOS will keep every large conversion running.
- **Verified conversion recovery:** saved compiled objects are checked before reuse. Completed work can survive an app close or failed attempt, so users do not have to repeat every successful compiler job.
- **Recover hours of work in seconds:** a PRAGMATA recovery report recorded 838 verified cached objects, one expected assembly miss and zero uncached C++ source bytes. Its reported 21.1-second compilation stage is a recovery-stage measurement, not the total conversion time.
- **Pause and resume conversions:** **Pause Conversion** stops new compiler jobs from starting while active jobs finish. **Resume Conversion** continues from validated saved work. Pause is cooperative, not instantaneous.
- **Recover interrupted conversions:** after an app close or failure, RecompileX retains the latest conversion report and can validate saved compiler objects when the user resumes. Translation and an unfinished compiler job may need to run again.
- **Know before recompiling:** the converter checks saved compilation work, shows verified cache hits and misses, and asks before starting substantial uncached compilation.
- **Save the linked game before packaging:** after native linking, RecompileX preserves a validated copy of the game library. If packaging fails, **4. Package Game** can retry with that library and the same base IPA without repeating native compilation.
- **Larger game packages:** the application permits up to 3 GiB per expanded IPA member and 3 GiB of aggregate expanded content, while retaining the ZIP32 archive ceiling of 4,294,967,294 bytes. These parser bounds do not guarantee that every iOS or LiveContainer installation of that size will work.
- **More reliable large-file handling:** large converted libraries are validated, hashed and copied in bounded chunks rather than being read entirely into memory.
- **Better storage and conversion diagnostics:** persistent reports include stage checkpoints, compiler activity, cache reuse, available memory and storage, linked-library sizes and packaging progress where the system provides those measurements.
- **Automatic game installation:** when supported by LiveContainer, RxProbe adds the converted game library and metadata to its Tweaks folder. After signing it there, open RecompileX from LiveContainer's app list to see the game in the library.
- **Native PS5 package inspection:** RxProbe can inspect public metadata in supported PS5 package structures and extract supported plaintext CNT metadata. Protected retail payloads remain unsupported; readable metadata does not mean a package is ready to convert.
- **Local development and builds:** RecompileX now has a single-command Mac mini build workflow with artifact verification and reusable local toolchain caches.

## PRAGMATA — our largest demonstrated conversion milestone

On December 23, 2026, PRAGMATA (PPSA02530) completed native ARM64 conversion on a physical iPhone. The converted library was linked, packaged, added to LiveContainer, signed and recognized in the RecompileX game library.

| Measurement | Reported result |
| --- | ---: |
| Functions discovered | 328,655 |
| Instructions translated | 32,036,061 |
| Verified cached objects recovered during a later recovery | 838 |
| Compilation stage during that recovery | 21.1 seconds |
| Final native game library | 1,189,381,848 bytes (about 1.19 GB) |
| Final IPA | 443,485,195 bytes |
| Final LiveContainer ZIP | 443,485,341 bytes |
| Successful packaging stage | 32.9 seconds |

These figures come from more than one conversion and recovery attempt; they are not one combined benchmark. The original full compilation completed 839 jobs over 84,258.5 seconds (about 23 hours 24 minutes), with 1,298,573,720 bytes of compiled objects, before the earlier app's packaging bound rejected the output. A later recovery reused 838 verified objects. The 21.1-second figure is only its compilation stage. A separate preservation attempt force-closed; revision `405ab8039d5a3dbb6d85fa46dbbe037a1bb1ec39` resolved that observed failure during the subsequent successful physical run. The precise cause of the earlier force close was not established.

The final conversion journal reported `state=completed` and `detail=CONVERSION COMPLETE`. RecompileX added `RecompileX-Game-PPSA02530.dylib` and its JSON metadata to LiveContainer's Tweaks folder. After signing, PRAGMATA appeared as **Ready** in the game library.

The later startup test loaded the native game library, initialized the guest memory arena and reached the game entry point. It then stopped at a branch target for which no translated code or bridge was available. Sixteen duplicate SDL Objective-C class warnings involving `libSceAgcDriver.prx` and `libSceAudioOut.prx` were also logged; their relationship to the startup stop is unknown. PRAGMATA launch, graphics, audio, controller input, gameplay and save/load remain unverified.

## Game compatibility

| Game | Conversion | Packaging / installation | Library | Runtime and gameplay |
| --- | --- | --- | --- | --- |
| Dreaming Sarah (PPSA02929) | Confirmed on iPhone | Confirmed | Confirmed | Gameplay, graphics, audio and controller input demonstrated in tested scenes; full playthrough and broader save/load validation pending |
| Mortal Kombat: Legacy Kollection (PPSA28068) | Confirmed on iPhone | Confirmed | Confirmed | Launch and gameplay demonstrated with a controller; saving and quitting to the library demonstrated |
| PRAGMATA (PPSA02530) | Confirmed on iPhone | Confirmed | Ready after signing; library load and entry-point execution confirmed | Startup blocked by an unresolved branch; graphics and gameplay pending |

RecompileX is experimental. Converting or packaging a game does not guarantee that it will launch or play correctly.

## Files

| File | What it is |
| --- | --- |
| `RxProbe-unsigned.ipa` | The converter app. Install it in LiveContainer, replacing an earlier version while keeping its data. |
| `RxPlayer-unsigned.ipa` | The empty RecompileX player for a first conversion. Do not install it directly. |
| `RxProbe-unsigned-manifest.json` | Converter build details and checksums. |
| `SHA256SUMS.txt` | SHA-256 checksums of the release files. |

## How to use it

Follow the [iPhone guide](../user/IOS-PLAY.md). In short:

1. Install `RxProbe-unsigned.ipa` in LiveContainer.
2. Tap **7. Convert Game** and choose your local game folder.
3. Choose your current RecompileX IPA, or `RxPlayer-unsigned.ipa` for your first conversion.
4. Review cache hits and misses. RxProbe asks before substantial uncached work. Keep it open while it converts. You may request a pause; active compiler work may need to finish first.
5. For a first game, import the generated `.ipa.zip` into LiveContainer. For later games, supported LiveContainer setups can add the library directly to Tweaks.
6. Sign the new game in LiveContainer's **Tweaks** tab, leave the game library switched off there, then reopen RecompileX from LiveContainer's app list.
7. Copy the game's data folder into RecompileX's Documents folder if it is not already there.

## Resuming a conversion

If a conversion was interrupted:

1. Open RxProbe and tap **Resume Conversion**.
2. Choose the same game folder and base IPA.
3. Review the cache validation results and confirm any substantial uncached work.
4. Let the converter continue. Verified completed objects can be reused. Translation and unfinished work may repeat.

If linking finished and a validated library was retained in `Documents/RecompileX-Linked`, use **4. Package Game** to retry with that library and the same base IPA. This is a packaging retry; a physical packaging-only retry has not been separately confirmed.

## Already using RecompileX?

Install the new RxProbe without deleting RecompileX's Documents folder. Keep `Documents/ConvertCache` to retain validated compiler objects. Linked output is stored separately in `Documents/RecompileX-Linked` when a conversion reaches the linked-output preservation stage. Generated IPA and ZIP files are also saved in RxProbe's Documents folder.

Use **8. Update RecompileX** to update the player in an existing RecompileX IPA without converting game code. This preserves the existing system libraries. To receive system-library updates carried by a newer empty player, convert a game onto that newer player; only reconvert existing games when the release notes say their generated code or ABI requires it.

## Good to know

- First-time conversion can take many hours and needs substantial free storage. Keep your iPhone plugged in.
- Pause is cooperative. It stops new jobs, but an active compiler job may need to finish. Translation and unfinished jobs can repeat after an interruption.
- Cache reuse depends on compatible game input, translator, compiler arguments, headers, toolchain and runtime ABI. Do not delete `ConvertCache` if you want to resume or save recompilation time.
- The 3 GiB member and expanded-content policies are app safety bounds. ZIP32's separate ceiling is 4,294,967,294 bytes; actual iOS and LiveContainer limits may be lower.
- Keep RxProbe and RecompileX as private apps in the main LiveContainer for automatic game installation. Sign file-based game libraries in Tweaks and leave them switched off.
- A controller is needed. On-screen controls remain deferred.
- Use your own already-decrypted game files. RecompileX does not decrypt, download or distribute games, and no game files leave the device during local conversion.
- Unsigned apps are signed by LiveContainer during installation. iOS 18 or newer is required by the current guide; this preview was physically tested on iOS 27.3.

## Changes since the December 19 preview

- **Large executable handling:** `e059bc0c` streams large executable translation, and `4489fa8d` bounds translation diagnostics and guest-image output.
- **Compiler scalability:** `9f3e6edb` bounds native compiler workloads; `6bae9556` adds adaptive scheduling for large translation units.
- **Unified local Mac build:** `1fb63215` introduces the local build driver; `72d4d3de` hardens orchestration and the M4 environment setup.
- **Cache and interruption recovery:** `260428e0` raises bounded packaging allowances and preserves linked output; `6cbfb6ef` adds verified cache preflight and recovery controls; `405ab803` checkpoints linked-output preservation and fixes the observed physical preservation-stage failure.
- **Native PS5 package tools:** `b77e72e5` adds package metadata inspection; `fa232d28` adds plaintext CNT extraction and the offline test fixture; `c509f13f`, `6c8ab49a`, `dbb72b0a` and `72b8a880` harden extraction, destination validation and safe publication.
- **iOS resource and sandbox fixes:** `9f9fca3b` aligns self-test resources with the app bundle; `638c6c04` and `6c8ab49a` improve safe sandbox-anchored extraction.

## Build details and release assets

The physically tested converter source revision is `405ab8039d5a3dbb6d85fa46dbbe037a1bb1ec39`. The expected artifact name recorded in the previous preparation task is `RxProbe-405ab8039d5a3dbb6d85fa46dbbe037a1bb1ec39-20261223T222918Z-3fdd7ff7ef7d-unsigned.ipa`; the draft currently contains `RxProbe-CURRENT-unsigned.ipa` instead. Its 29,046,299-byte size and API-reported digest are listed above, but the file is not available locally. Do not rename or certify it until it is downloaded and its source-bound provenance, ZIP integrity and complete IPA contents are verified. Build-tool versions, minimum OS, embedded player update, license files and actual checksum agreement remain unverified.

The only currently published empty-player candidate is the `RxPlayer-unsigned.ipa` from the December 19 preview (55,031,619 bytes; SHA-256 `d6e9e080e99879e459609bce236e272bf2032f1d50bf9b4197ccd8d215e8e688`). It was not rebuilt for Preview 4. Its December 19 release notes identify it as the December 17 base with `libc.prx` from `8142c07d8978d6d0ca540c0b0003d4ff110ccd6c` and `libSceNpManager.prx` from `37c276ef64f4be5480ea5425fb75b5dd5975fea0`; the other 435 files were reported byte-identical to the December 17 base. The matching Preview 4 player update embedded in the tested RxProbe is unavailable here, so this older empty player has not been independently confirmed compatible with the Preview 4 converter. Do not substitute it until the artifact and player relationship pass the existing replacement verification.

Expected public release assets are `RxProbe-unsigned.ipa`, `RxPlayer-unsigned.ipa`, `RxProbe-unsigned-manifest.json` and `SHA256SUMS.txt`. Only the differently named RxProbe IPA is attached at present. Full SHA-256 values and sizes must come from verified files. No converted game data is included.

## Source and licenses

RecompileX is a fork of [AnyPS5](https://github.com/boykopovar/AnyPS5) and is licensed GPL-2.0-only. RxProbe includes LLVM, clang and lld (Apache-2.0 WITH LLVM-exception); the player includes MoltenVK, SDL and FFmpeg. Preserve the release's actual third-party notices and license files, and verify them against the distributed artifacts before publication.

RecompileX is not affiliated with Sony Interactive Entertainment or Apple. PlayStation and PS5 are trademarks of Sony Interactive Entertainment Inc.

Recompile locally. Play natively.

## Prepublication checklist

- Download the draft's `RxProbe-CURRENT-unsigned.ipa` through an authenticated file-capable path or have the user attach the same bytes locally. Compare its bytes with the expected physically tested artifact and provenance report before renaming it to `RxProbe-unsigned.ipa`.
- Verify full ZIP/IPA integrity, SHA-256, ARM64 executable, iPhoneOS platform, minimum iOS version, Xcode/SDK, embedded Clang/LLVM/LLD, `PlayerUpdate.zip`, license files and absence of game files.
- Obtain and verify the compatible empty RxPlayer bytes and their provenance. The December 19 public asset is a candidate only until checked against Preview 4's embedded player update.
- Generate `RxProbe-unsigned-manifest.json` and `SHA256SUMS.txt` from verified assets; independently recheck them.
- Populate the existing draft's empty body with these notes after final evidence review. The existing tag is `recompilex-preview-2026-12-23`; keep it a prerelease draft.
- Update the repository About description through GitHub Settings. Do not publish this draft or deploy the website until reviewed and explicitly authorized.
