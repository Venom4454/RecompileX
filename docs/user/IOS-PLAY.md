# Convert and play a game on your iPhone

RecompileX turns the code of a PS5 game you own into a native iPhone app, right on your phone. Your game files never leave the device, and nothing is uploaded.

> **Status: early preview.** Dreaming Sarah and Mortal Kombat: Legacy Kollection have demonstrated gameplay. On December 23, 2026, PRAGMATA completed native conversion and packaging on an iPhone, installed in LiveContainer and reached its guest entry point. Startup stopped at an unresolved branch, so PRAGMATA gameplay is not confirmed. Preview 4 documentation is being prepared; download the newest release that is actually available from the [Releases page](https://github.com/icbto09/RecompileX/releases). Prefer a computer? See [Convert a game on a PC](PC-CONVERT.md).

## What you need

- **An iPhone with iOS 18 or newer.** Conversion is heavy work, so a recent iPhone helps. The Preview 4 PRAGMATA conversion and launch test used an A20 Pro phone on iOS 27.3.
- **LiveContainer,** already installed and working on your iPhone. RecompileX apps run inside it.
- **Your own game files, already decrypted:** the game's folder with `eboot.bin` and the `sce_sys` folder inside. RecompileX does not decrypt, download or share games.
- **Two RecompileX files:**
  - **RxProbe** (`RxProbe-unsigned.ipa`), the converter app.
  - **The RxPlayer base** (`RxPlayer-unsigned.ipa`), the empty player your game gets built into. Follow the selected release's notes for the matching base and any player-update requirements.

  *Download from the [Releases page](https://github.com/icbto09/RecompileX/releases). Use the newest release that is actually published.*
- **Several GB of free space,** potentially much more for a large game. The converter keeps generated source, saved compiler objects and temporary output while it works.
- **A charger.** Plug in while converting.

## Step 1: Put your files on the iPhone

1. Open the **Files** app.
2. Copy your game's folder (the one holding `eboot.bin` and `sce_sys`) somewhere easy to find, such as **On My iPhone**.
3. Save `RxPlayer-unsigned.ipa` there too.

## Step 2: Install the converter

1. Open **LiveContainer**.
2. Tap **+** and choose `RxProbe-unsigned.ipa`. LiveContainer signs and installs it.
3. Launch **RxProbe** from LiveContainer.

## Step 3: Convert your game

1. For a separate offline test, you can turn on **Airplane Mode** before converting. PRAGMATA's December 23 conversion was local to the iPhone but was not explicitly tested in Airplane Mode.
2. In RxProbe, tap **7. Convert Game**.
3. **First** choose your **game's folder**, the one with `eboot.bin` in it.
4. **Then** choose the matching **`RxPlayer-unsigned.ipa`**. An existing RecompileX game IPA can also be selected when the release notes say it is compatible.
5. RxProbe validates the player and checks the saved compiler cache before starting expensive jobs. Review the hit/miss report. It asks before substantial uncached compilation.
6. **Leave RxProbe open** while it runs. The screen stays on by itself. Tap **Pause Conversion** to request a pause. It stops new compiler jobs from starting, but an active job may need to finish first. Tap **Resume Conversion** to continue.

When conversion and packaging finish, a share sheet opens. Save the report and exported files if prompted:

- `RecompileX-Game-….ipa.zip`, the app to install;
- `RecompileX-Game-….ipa`, the same app unzipped;
- `RecompileX-Game-…-convert.json`, a small report. Keep it in case you need help.

## Step 4: Install your game

1. If LiveContainer shows `RecompileX-Game-<title ID>.dylib` and its JSON in **Tweaks**, tap the signing button. Leave the game library switched off there, then reopen RecompileX from LiveContainer's app list.
2. Otherwise, tap **+** in LiveContainer and choose `RecompileX-Game-….ipa.zip` (or the `.ipa`). It installs as **RecompileX**. Replacing an existing RecompileX normally keeps its Documents folder, with games and saves.

## Step 5: Add the game's data

The app holds the game's code. The game's pictures, sounds and other data go into the app's Documents folder.

1. In LiveContainer, open the RecompileX app's settings and note its **data folder** name. LiveContainer keeps each app's files in their own folder.
2. In **Files**, go to **On My iPhone › LiveContainer › Data › Application ›** *that folder* **› Documents**.
3. Copy your game's folder there as it is; current previews find game folders by their metadata and do not require renaming it to `app0`.

## Step 6: Play

1. Launch **RecompileX** from LiveContainer.
2. Connect a controller (a GameSir G8+ and a DualShock 4 have been tested). On-screen controls are coming.
3. **Foldable iPhones:** RecompileX from the December 18 preview or newer fills the screen when opened unfolded. If yours shows a black screen, update it with RxProbe's **8. Update RecompileX**.

## Your game library

RecompileX is one app that holds all your converted games:

- **Add a game in LiveContainer, without importing** (RxProbe and RecompileX from the December 19 preview on, both installed as private apps in the main LiveContainer): convert the game as in Step 3. RxProbe also puts it in LiveContainer's **Tweaks** folder as `RecompileX-Game-<title ID>.dylib.disabled`, which LiveContainer never loads into other apps. It shows in LiveContainer's **Tweaks** tab, switched off; leave it that way. **Sign it once:** in the Tweaks tab, tap the signing button at the top right. Then close RecompileX and open it **from LiveContainer's app list**, and the library lists the game. If a game says it cannot load because of a missing code signature, sign again in the Tweaks tab. The first time, import the ZIP once so your RecompileX can read games added this way.
- **Add a game by importing** (outside LiveContainer, or with an older RecompileX): in Step 3, choose your **current RecompileX game IPA** (the last `RecompileX-Game-….ipa` you made) as the second file. The new game is added and your other games stay. Choosing `RxPlayer-unsigned.ipa` instead starts an empty library.
- **Install it:** import the new ZIP in LiveContainer, or install the IPA with your signing app, and replace the existing **RecompileX** app. Your saves and game folders are in its Documents folder, which LiveContainer normally keeps when you replace an app. If your games don't show up, check that their folders are in the Documents folder of the data folder RecompileX uses.
- **Game data:** copy each game's folder into the app's **Documents** folder as it is; there's no need to rename it. A Dreaming Sarah folder already named `app0` keeps working, saves included.
- **Play:** RecompileX opens on a **library** with each game's title and icon. Tap a game to start it.
- **Cache and resume:** RxProbe keeps validated compiled objects in `Documents/ConvertCache/<title ID>`. If the app closes or conversion fails, tap **Resume Conversion**, choose the same game folder and base IPA, then review the cache preflight. Valid completed objects can be reused; translation and unfinished work may repeat. Keep `ConvertCache` to preserve that work.
- **Packaging retry:** after linking, RecompileX can preserve a validated library under `Documents/RecompileX-Linked`. If packaging fails, tap **4. Package Game**, choose the same unsigned base IPA and the retained `Game.dylib`. This retries packaging without another compile; the base must match the retained recovery manifest.
- **Update RecompileX without converting:** when a new RxProbe comes out, install it, tap **8. Update RecompileX** and choose your current RecompileX IPA (the last `RecompileX-Game-….ipa` you made). In about a minute it makes a copy with the new player and all your games, ready to import or install like any other conversion. You only need to convert a game again when a release says that game needs it.
- **Remove a game:** swipe left on it and tap **Remove**. **Remove game** keeps its folder and saves, so adding it again brings it back as it was; **Remove game and its files** also deletes the game's folder and its saves. Outside LiveContainer, RecompileX can't change its own files, so a removed game is hidden from the library and its code still takes space until you install a RecompileX converted again.
- **In-game menu:** tap the screen with **three fingers**. You can change the **display**, show or hide the **diagnostics**, **quit to the library** or resume.
- **Display:** choose how the picture fills your screen. **Fit** shows the whole picture with black bars, **Fill** removes the bars by cropping the edges, **Stretch** removes them by stretching the picture, and **Zoom in** and **Zoom out** go from 100% to 300% in 10% steps. RecompileX remembers the choice for each game. Quitting closes RecompileX; open it again from LiveContainer to pick another game. Save in the game first, because unsaved progress is lost.
- **Diagnostics:** a small overlay with frames per second, CPU and memory use, how hot the phone is running and the battery level. Turn it on for every game in the library's **Settings**, or from the in-game menu. iPhones don't let apps read the battery's temperature, so the overlay shows the phone's heat level (normal, warm, hot or critical) instead.
- **On-screen controls** are planned for later. For now, use a controller.
- **Older RxProbe** (the December 17 preview) makes one app per game: each new conversion replaces the last, and the game's folder must be named `app0`.

## If something goes wrong

- **"Conversion failed: …"** The message says what went wrong. Tap **Copy** (or **Export**) under the buttons to save the whole log.
- **"cannot open … No such file or directory":** pick the files again and restart the conversion.
- **The conversion stopped or the app closed:** open RxProbe and tap **Resume Conversion**. Review cache hits and misses. If a validated linked library was retained, use **4. Package Game** instead. The app does not report a partial game as installed.
- **The game says `app0` or `Game.dylib` is missing:** redo Step 5, or reinstall the converted app.
- **Asking for help:** share the RxProbe log, the `-convert.json` report and the game's `Documents/player.log`. They hold no game files.

Pause and reboot recovery have not yet been physically tested on every iOS device. Pause is cooperative rather than immediate. A compiler object can be reused only after its completed file and digest have been validated.

## Privacy

Everything happens on your phone. RecompileX never uploads your games, and the converted app is for your own use.
