<p align="center"><img src="docs/assets/branding/recompilex-logo.webp" width="300" alt="RecompileX logo"></p>
<h1 align="center">RecompileX</h1>
<p align="center"><strong>Recompile locally. Play natively.</strong></p>
<p align="center">Native PS5-to-ARM64 game recompilation for iOS. Convert games entirely on your iPhone, resume interrupted conversions, and play supported titles natively through RecompileX and LiveContainer. No game uploads or cloud compilation required.</p>

## About

RecompileX builds on AnyPS5 to translate PS5 x86-64 game code into native ARM64 code and run it on iOS through RxPlayer and LiveContainer. Conversion happens locally on your iPhone or computer; the iPhone path does not upload game files or use cloud compilation.

Games can be converted on the iPhone itself or on a computer, and the resulting native game runs on iOS. Dreaming Sarah was converted from its original game files on an iPhone and played with graphics, audio and a controller in tested scenes. On December 23, 2026, PRAGMATA completed native conversion, packaging and automatic LiveContainer installation on an iPhone. Its library loaded and the guest reached its entry point, but startup stopped at an unresolved translated branch; PRAGMATA gameplay has not been confirmed.

## Get started

RecompileX converts a PS5 game you own into a native iPhone app. Your files stay on your device; RecompileX does not decrypt, download or share games.

- **[Download the latest available preview](https://github.com/icbto09/RecompileX/releases)**: the converter app and the player for iPhone. Preview 4 documentation is being prepared; its release assets still require final verification.
- **[Convert and play a game on your iPhone](docs/user/IOS-PLAY.md)**: no computer needed.
- **[Convert a game on a PC](docs/user/PC-CONVERT.md)**: Linux, or Windows with WSL.

## Compatibility snapshot

On December 15, 2026, physical iPhone Duo testing demonstrated interactive gameplay, graphics, music, sound effects and GameSir G8+ controller input through LiveContainer.

![Dreaming Sarah gameplay](docs/assets/gameplay/dreaming-sarah-gameplay.webp)
![Dreaming Sarah main menu](docs/assets/gameplay/dreaming-sarah-menu.png)

| Title | Conversion | Packaging and install | Library | Launch and entry | Graphics | Audio | Controller | Gameplay | Save/load |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Dreaming Sarah (PPSA02929) | Confirmed on iPhone | Confirmed | Confirmed | Confirmed | Demonstrated | Demonstrated | Demonstrated | Demonstrated in tested scenes | Broader validation pending |
| Mortal Kombat: Legacy Kollection (PPSA28068) | Confirmed on iPhone | Confirmed | Confirmed | Confirmed | Demonstrated | Not separately tested | Demonstrated | Demonstrated | Saving and quitting to the library demonstrated |
| PRAGMATA (PPSA02530) | Confirmed on iPhone | Confirmed | Ready after signing | Library loaded; entry point reached | Pending | Pending | Pending | Pending; startup branch unresolved | Pending |

PRAGMATA reaches its native entry point and then stops at a branch target that has no translation or bridge. Its game-library **Ready** status records library recognition after signing; it does not mean the game launches or is playable. Graphics and gameplay remain unverified.

### First playable title — Dreaming Sarah

On December 15, 2026, physical iPhone testing demonstrated interactive gameplay, graphics, music, sound effects and GameSir G8+ controller input through LiveContainer.

![Dreaming Sarah gameplay](docs/assets/gameplay/dreaming-sarah-gameplay.webp)
![Dreaming Sarah main menu](docs/assets/gameplay/dreaming-sarah-menu.png)

## Architecture

```text
Local PS5 game files
  -> AnyPS5-derived relinker
  -> Static x86-64 to C++ translation
  -> Native ARM64 compilation and linking
  -> Game.dylib + native system libraries
  -> RxPlayer / LiveContainer
  -> Vulkan / MoltenVK / Metal presentation
```

## Roadmap

Each step is checked on a physical iPhone before it is marked done; dates show when the result was confirmed.

- [x] Native ARM64 game execution on iOS, first rendered frame (December 15, 2026)
- [x] First interactive gameplay with audio and controller input (December 15, 2026)
- [x] Phase A: native code generated on the iPhone, packaged and run natively, including in Airplane Mode (December 16, 2026)
- [x] Phase B: game packaging on the iPhone (December 16, 2026)
- [x] Phase C: clang and LLD on the iPhone, byte-identical to the desktop build (December 17, 2026)
- [x] Phase D: whole-game conversion on the iPhone, 27 minutes for Dreaming Sarah (December 17, 2026)
- [x] Offline conversion from game files to gameplay, end to end on the iPhone (December 17, 2026, 2:03 PM PST)
- [x] Game library, an in-game RecompileX menu with quit to library, and a diagnostics overlay; a second title, Mortal Kombat: Legacy Kollection, converted on the iPhone (December 18, 2026)
- [x] Large-scale native conversion, verified compiler-cache recovery, large-library packaging and automatic LiveContainer installation demonstrated with PRAGMATA (December 23, 2026; startup/runtime compatibility remains in progress)
- [ ] Resolve PRAGMATA's startup branch and validate launch, graphics, audio, controller input and gameplay
- [ ] Improve first-time compilation speed and validate pause, reboot and interrupted-conversion recovery on device
- [ ] Broaden system-library and graphics compatibility across games and devices
- [ ] On-screen controls

## Documentation

- [Convert and play on your iPhone](docs/user/IOS-PLAY.md)
- [Convert on a PC](docs/user/PC-CONVERT.md)
- [Development status](docs/dev/DEVELOPMENT_STATUS.md)
- [Development tasks](docs/dev/DEVELOPMENT_TASKS.md)
- [Recompiler](docs/dev/RECOMPILER.md)
- [iOS port and on-device conversion](docs/dev/IOS.md)
- [Preview 4 release notes draft](docs/releases/recompilex-preview-2026-12-23.md)
- [Build instructions](docs/dev/BUILD.md)
- [Architecture](docs/dev/ARCHITECTURE.md)
- [Input mapping](docs/user/INPUT_MAPPING.md)
- [Contributing](CONTRIBUTING.md)

## Upstream credits

RecompileX is a fork of [AnyPS5](https://github.com/boykopovar/AnyPS5) by boykopovar and its contributors. Their executable relinking, system library implementations and shader recompilation form the foundation of this project. RecompileX focuses on native ARM64 recompilation, iOS integration and the future on-device workflow. Upstream compatibility and progress statistics are not RecompileX compatibility claims. The original AnyPS5 README and translated versions are preserved in the [upstream documentation archive](docs/upstream/README.md).

## Disclaimer and license

This independent research and interoperability project is not affiliated with Sony or Apple. PlayStation and PS5 are trademarks of Sony Interactive Entertainment. Game screenshots are provided to document compatibility; game rights belong to their respective owners. No game binaries, firmware or cryptographic keys are distributed in this branding package. Users are responsible for lawful acquisition and use of game files.

Licensed under [GNU General Public License version 2 only](LICENSE). Existing upstream copyright and third-party notices must be preserved.
