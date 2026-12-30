<div align="center">

<img src="docs/images/banner.jpg" alt="A Pokopia town with a Pokémon Center, gardens, a pond and many Pokémon" width="100%">

# Pokémon Pokopia on PS5

**Build a town, make friends with its Pokémon and visit other players' islands in this native PS5 port of the Switch 2 game.**

![Platform](https://img.shields.io/badge/platform-PS5%20homebrew-0070D1?style=for-the-badge&logo=playstation&logoColor=white)
[![Release](https://img.shields.io/github/v/release/CallMeBrado/Pokopia-PS5-Recomp?style=for-the-badge&color=FFC933&label=release)](https://github.com/CallMeBrado/Pokopia-PS5-Recomp/releases/latest)
![Frame rate](https://img.shields.io/badge/up%20to-120%20fps-7B4DFF?style=for-the-badge)
![Resolution](https://img.shields.io/badge/up%20to-1440p-3EC98A?style=for-the-badge)

[![Get it on RecompStore](https://recompstore.com/assets/press/badge-dark.svg)](https://recompstore.com/game/PPSA94011)

[**Download**](https://github.com/CallMeBrado/Pokopia-PS5-Recomp/releases/latest) · [Features](#features) · [Install](#install) · [First launch](#first-launch) · [Play online](#play-online) · [Mods](#mods) · [Picture choices](#picture-choices) · [PS5 settings](#ps5-settings) · [Help](#help) · [Build it](#build-it)

</div>

---

## Features

- 🎮 **Its own app** with an icon and launch art. The game's code runs natively on the PS5, without an emulator.
- ⚡ **60 fps in the game world,** even in towns full of Pokémon. On a 120 Hz TV you can turn off the cap or show up to 120 fps with frame generation.
- 🖼️ **A sharper picture.** Render at up to 1440p and upscale with FSR 1.
- 🌐 **Link Play over the internet** with other PS5 players and with [Recompia](https://github.com/Dittobyte/Recompia) players on PC. Your router needs no setup.
- 🧩 **Mods** from the [Modtopia](https://github.com/Dittobyte/modtopia) hub, picked from a list in the game, or your own `.pkmod` files.
- 🔊 **Made for the DualSense.** Rumble, light bar colors and Pokémon cries from the controller's speaker, with PlayStation, Nintendo or Xbox button prompts.
- 💾 **A save for each PS5 profile,** backed up while you play. You can also bring your save from Mariachii or ProsperoEden.
- 🏝️ **The Expansion Pass** from your own copy.
- 📷 **Photos** from the game's album in the PS5's Media Gallery.

> [!NOTE]
> The game isn't included. You need your own dump of Pokopia **2.0.1 or 3.0.0**. On the first launch you send it to the PS5 from a computer's browser.

## Screenshots

Captured on PS5. The two setup pictures are the port's own screens with an example address. Select a picture to see it at full size.

| Title screen | Talk to Pokémon |
| :---: | :---: |
| [<img src="docs/images/title-screen.jpg" alt="Title screen with the PlayStation Edition banner and a Cross button prompt">](docs/images/title-screen.jpg) | [<img src="docs/images/talk-to-pokemon.jpg" alt="Talking to Charmander in the tall grass">](docs/images/talk-to-pokemon.jpg) |
| **Explore the wasteland** | **Your town at night** |
| [<img src="docs/images/explore.jpg" alt="Following Tangrowth through a dry valley, with PlayStation button prompts">](docs/images/explore.jpg) | [<img src="docs/images/town-at-night.jpg" alt="Pokémon resting by campfires in a town at night">](docs/images/town-at-night.jpg) |
| **Setup on the TV** | **Send your files from a browser** |
| [<img src="docs/images/setup-screen.png" alt="Setup screen with the address to open and the progress of the upload">](docs/images/setup-screen.png) | [<img src="docs/images/setup-page.png" alt="Browser page for sending the game files and DLC">](docs/images/setup-page.png) |

## What you need

| | |
| --- | --- |
| **PS5** | Jailbroken, with [ShadowMountPlus](https://github.com/drakmor/ShadowMountPlus) and an ELF loader on port 9021 (such as etaHEN or elfldr) running |
| **Game** | Your own decrypted dump of Pokopia 2.0.1 or 3.0.0: a `.nup` package, or the `exefs` and `romfs` folders |
| **Computer** | A browser on the same network as the PS5, to send the game once |
| **Space** | About 1 GB for the app, and 7.3 GB (2.0.1) or 8.3 GB (3.0.0) for the game files |
| **TV** | 120 Hz for more than 60 fps |
| **Expansion Pass** | Optional. Your own decrypted `.nsp` |

## Install

The download has the port and the game's code translated for the PS5, but none of the game's own files.

### With RecompStore

1. Open **Games** in [RecompStore](https://github.com/elripalda/RecompStore) on your PS5.
2. Find [Pokopia PS5](https://recompstore.com/game/PPSA94011) by **CallMeBrado** and choose **Install**.
3. Open it from the home screen and follow [First launch](#first-launch).

### Manually

You need a computer with an FTP program, such as [FileZilla](https://filezilla-project.org), and an FTP server running on the PS5.

1. Download `PPSA94011-<version>.zip` from the [latest release](https://github.com/CallMeBrado/Pokopia-PS5-Recomp/releases/latest) and unzip it. You get a folder named `PPSA94011`.
2. Connect the FTP program to your PS5's address. The port is usually `2121`.
3. Copy the whole `PPSA94011` folder into `/data/homebrew/`, so that this file exists:

   ```text
   /data/homebrew/PPSA94011/eboot.bin
   ```

4. Run ShadowMountPlus and wait until **Pokopia PS5** is on the home screen.
5. Open it and follow [First launch](#first-launch).

### Update

> [!IMPORTANT]
> Save, close the game and **keep `/data/pokopia/` as it is**. It holds your saves, settings and mods, and the game files you sent from the browser.

- **RecompStore:** install the update there.
- **Manually:** copy the new `PPSA94011` folder over the old one and choose to overwrite. **Don't delete the old folder first:** game files you copied by FTP are in it, and so are your saves if you moved the [data folder](#saves-and-backups) there.

In the game, **Port settings → Game → Updates** shows whether there is a newer version and what changed.

## First launch

1. **Open the address.** The TV shows one like `http://192.168.1.20:8080`. Open it in a browser on a computer on the same network.
2. **Send your game.** Drop your `.nup` on the page, or the folder that holds `exefs` and `romfs`. Your whole dump folder works too: only those two are sent.
3. **Add the rest, if you like.** The same page takes the Expansion Pass (`.nsp`) and a save: the folder with `G00`, `S00` and `B00`, and `E00` from game 3.0.0.
4. **Choose Restart game** on the TV with Cross or Circle. The first start can stay black for a few seconds.

If the transfer stops, send the same files again. The ones the PS5 already has are skipped. To open this screen again later, for example after a game update, choose **Port settings → Game → Game files**.

If you have a Pokopia save in Mariachii or ProsperoEden on the same PS5, the setup screen offers to copy it. Press **Triangle**.

<details>
<summary><b>Copy the game files by FTP instead</b></summary>

Copy the `exefs` and `romfs` folders of your dump into `/data/homebrew/PPSA94011/game/`, so that these files exist:

```text
/data/homebrew/PPSA94011/game/exefs/main
/data/homebrew/PPSA94011/game/romfs/LI_C0_R.IDX
```

A 2.0.1 dump has both folders in `updates/655360`. The game checks the version when it starts.

</details>

## Play online

The game's **Link Play** works over the internet. PS5 players and [Recompia](https://github.com/Dittobyte/Recompia) players on PC see the same rooms and can visit each other's islands. It's on by default.

| What you want | How to do it |
| --- | --- |
| **Host your island** | Open Link Play in the game and host as usual. Anyone can find your room with the game's search |
| **Play with friends only** | Set a **Link Code** in the game before you host. Only players who enter it can join |
| **Visit someone** | Open Link Play and search, then pick a room. For a private one, enter the host's Link Code |
| **Stay offline** | Set **Port settings → System → Link Play** to **Off** |

Everyone in a room needs the same game version, 2.0.1 or 3.0.0, and the same gameplay mods. Mods that only change how the game looks or sounds don't matter. Rooms go through Recompia's public relay, with [its author's permission](https://github.com/Dittobyte/Recompia/issues/1180).

## Mods

Pokopia PS5 runs [Modtopia](https://github.com/Dittobyte/modtopia) mods (`.pkmod`) with game 2.0.1 and 3.0.0. Open **Port settings → Game → Mods**.

| What you want | How to do it |
| --- | --- |
| **Get mods in the game** | Choose **Get mods from the Modtopia hub**. It lists the community's mods that run on the PS5 with your game version |
| **Add your own from USB** | Put the `.pkmod` files at the top of a USB drive, or in `Pokopia` or `Pokopia/mods` on it, and choose **Import mods from USB** |
| **Add your own by FTP** | Copy them to `/data/pokopia/mods` |
| **Turn a mod on or off** | Select it and press the confirm button. **Triangle** opens its settings |

Choose **Restart the game to apply changes** when you're done.

> [!WARNING]
> Nobody reviews community mods. Some contain code, and the game asks you before it runs any. Only allow mods you trust.

## Picture choices

Change these in **Port settings → Graphics**. A new render resolution applies at the next start.

| What you want | Render resolution | Frame rate cap | Frame generation | What you get |
| --- | --- | --- | --- | --- |
| **The default** | 1080p | 60 fps | Off | 60 fps at the game's own size |
| **Sharpest at 60 fps** | 1296p | 60 fps | Off | 60 fps outdoors |
| **Smoothest** | 1080p | 60 fps | MihawkGen or Lossless | 120 fps on the TV: 60 real, 60 generated |
| **Most real frames** | 1296p | Uncapped | Off | About 67 to 81 fps outdoors |
| **Sharpest of all** | 1440p | 60 fps | Off | About 55 fps outdoors. Experimental |

Measured on a PS5. The uncapped runs used game 3.0.0 on a 120 Hz TV: 67 fps at the coast, 77 in town and 81 in a built-up Rocky Ridges. Even uncapped, story scenes, menus and loading screens stay at 60 fps, which they were made for.

**Frame generation** needs the FSR 1 upscaler and a TV at least twice as fast as the cap, so 30 fps shows as 60 on any TV. It pauses on loading screens. You can also render at 720p or 900p, cap the game at 30 fps, switch to the Bilinear upscaler and set how sharp FSR 1 looks.

<details>
<summary><b>Use Lossless Scaling for frame generation</b></summary>

MihawkGen is built in. Lossless uses your own copy of [Lossless Scaling](https://store.steampowered.com/app/993090/):

1. In Steam on a computer, switch Lossless Scaling to its **lsfg-vk** beta branch.
2. Copy `Lossless.dll` from its folder to a USB drive, at the top or in a folder named `Pokopia`.
3. Put the drive in the PS5 and choose **Port settings → Graphics → Lossless Scaling file**.
4. Set **Frame generation** to **Lossless**.

Lossless Scaling 3.3 can't be used yet. Its LSFG 4.0 has no Vulkan version, so the port runs LSFG 3.1.

</details>

## PS5 settings

Hold the **touchpad for about a second** to open **Port settings**. Use **L1 / R1** to switch tabs. A quick tap still goes to the game.

<div align="center"><img src="docs/images/ps5-settings.png" alt="The Graphics, Controls, System and Game tabs of Port settings" width="100%"></div>

| Tab | What you can change |
| --- | --- |
| **Graphics** | Frame rate cap, render resolution, upscaler, FSR sharpness, frame generation and the Lossless Scaling file |
| **Controls** | Button prompts, confirm button (Circle or Cross), vibration and the controller speaker's volume |
| **System** | FPS counter, debug info, Link Play, data folder, save backups and anonymous logs |
| **Game** | Game files, emulator save, DLC, mods and updates |

### Saves and backups

Each PS5 profile has its own save.

| Setting | What it does |
| --- | --- |
| **System → Save backups** | Goes back to an earlier save. The port copies your save at the start and every half hour. It keeps the three newest copies, plus one a day for four earlier days |
| **Game → Emulator save** | Copies your save from Mariachii or ProsperoEden on the same PS5. The emulator's own save is only read, never changed |
| **System → Data folder** | Keeps saves, settings, mods and DLC on the console in `/data/pokopia`, or in `pokopia-data` in the game's own folder, on the same drive as the game |

For the first two, pick a save with Left and Right, then confirm. The game restarts with it, and the save you had becomes a backup too. A save from game 3.0.0 doesn't work with 2.0.1 game files.

> [!WARNING]
> If the data folder is in the game's own folder, deleting the game also deletes your saves.

<details>
<summary><b>Where the files are</b></summary>

| Path on the PS5 | What it holds |
| --- | --- |
| `/data/pokopia/save-r40/profiles/<user id>/` | A profile's save. `profile.txt` names the profile, and `backups` holds the copies |
| `/data/pokopia/save-backups/` | The save that was there before you sent one from the browser |
| `/data/pokopia/game/` | Game files sent from the browser |
| `/data/pokopia/mods/`, `/data/pokopia/dlc/` | Where you can copy `.pkmod` and `.nsp` files by FTP |
| `/data/pokopia/screenshots/` | JPEG copies of the photos you saved to the Media Gallery |
| `/data/pokopia/port-settings.ini` | Your Port settings |
| `/data/pokopia/ps5-game-boot-r65.txt` | The port's log |

A save copied to `save-r40/account` moves to the next profile without a save that starts the game.

When you change **Data folder**, the game restarts and copies everything over. The old copy stays as a backup, and files already in the new place move to a `replaced-` folder there. Game files in `/data/pokopia/game` aren't copied. The game goes on reading them from there, unless you move that folder into `pokopia-data` by FTP. Saves belong to a PS5 profile, so another console may not find them by itself.

</details>

### Expansion Pass

Send your own **decrypted** `.nsp` from the setup page and start the game again. By FTP, copy it to `/data/pokopia/dlc/`, choose **Port settings → Game → DLC** and restart the game. Once it shows as installed, you can delete the `.nsp`.

## Help

| What you see | What to do |
| --- | --- |
| The setup page won't open | Type the exact address from the TV, with `http://` and the number at the end. The computer and the PS5 have to be on the same network |
| Your game files are refused | The dump has to be version 2.0.1 or 3.0.0, and decrypted |
| "Restart game" doesn't restart it | Check that the ELF loader is running, or close the game and open it again yourself |
| Circle confirms and Cross goes back | Set **Controls → Confirm button** to **Cross** |
| It stays at 60 fps | Check that the TV and the PS5's video output have 120 Hz turned on. Then set the frame rate cap to **Uncapped** or turn on frame generation |
| Link Play finds no rooms | Usually nobody with your game version and gameplay mods is hosting right now. Try again later, or host yourself |
| Your save is missing | Start the game with the PS5 profile you played with before |
| The Expansion Pass is refused | The `.nsp` has to be decrypted and made for Pokopia |
| Something in the game is invisible | The port may lack one of the game's shaders. Zip the folder `/data/pokopia/debug/missing/` and attach it to an issue, so the next release can include it |

Still stuck? [Open an issue](https://github.com/CallMeBrado/Pokopia-PS5-Recomp/issues) and attach the port's log, `/data/pokopia/ps5-game-boot-r65.txt`.

## Privacy

- **Anonymous reports are on by default** and help to fix problems. They hold the port version, console model, system software and frame rate, the port's log, and a small picture of the game every few minutes, which can show names.
- The maintainer can also watch a game live, without a sign on the screen. Those pictures are only sent while someone is watching and are never saved.
- Reports carry a random ID and nothing that identifies your console or account. The server keeps no IP addresses.
- To turn them off, set **Port settings → System → Send anonymous logs** to **Off**. Before the first launch, you can set `anonymous_logs = 0` in `/data/pokopia/port-settings.ini`. This also stops the check for updates.

[docs/TELEMETRY.md](docs/TELEMETRY.md) lists everything they hold.

## Build it

You don't need this to play. The Windows builder makes the whole title from your own dump, as its own app `PPSA94010`.

You need Windows 10 or 11 (64-bit), an internet connection for the first build, about 45 GB free on an NTFS drive while it builds, and about 15 GB for the result.

1. Download `PokopiaPS5Builder-<version>.exe` from the [latest release](https://github.com/CallMeBrado/Pokopia-PS5-Recomp/releases/latest) and open it.
2. Pick your **Pokopia dump**: a folder, or a package with **.nup...**. Then pick a **Local output folder**.
3. Choose what to make under **Export as**.
4. Select **Build**. The first build takes one to three hours. If you stop it, **Build** goes on where it stopped.

| Export as | How to install it |
| --- | --- |
| **Folder** | Copy `PPSA94010` into `/data/homebrew/` |
| **exFAT image** or **UFS2 image** | Copy the `.exfat` or `.ffpkg` file to a [place ShadowMountPlus scans](https://github.com/drakmor/ShadowMountPlus#game-locations-and-scanning), such as the top of a USB drive |
| **Upload directly to PS5 over FTP** | Start the PS5's FTP server first and enter its IP address. The builder uploads the title for you |
| **Game package for RecompStore** | You don't need it. The RecompStore version already has the translated game |

Run ShadowMountPlus afterwards. To update, build again with the newest builder. For a folder or FTP upload, move the old `PPSA94010` folder out of `/data/homebrew/` first. If your [data folder](#saves-and-backups) is in it, move `pokopia-data` into the new one.

<details>
<summary><b>What your dump should look like</b></summary>

```text
Pokopia dump/
├── base/
└── updates/
    └── 655360/
        ├── exefs/
        └── romfs/
```

This is game 2.0.1. Game 3.0.0 has another number instead of `655360`. A folder that holds `exefs` and `romfs` works too. `exefs` has to hold the decrypted NSO files, and `romfs` the extracted files, with `LI_C0_R.IDX` among them. The builder unpacks a `.nup` first, which needs as much free space again as the file itself.

The home screen icon comes from your dump if it has one. **Choose...** picks your own image. **Keep the intermediate files** makes later builds faster and takes about 30 GB.

</details>

<details>
<summary><b>Build from source</b></summary>

The builder runs [`winbuild.py`](ps5/build/winbuild.py), which you can also run by hand on Windows, without WSL:

```text
python ps5/build/winbuild.py --config winbuild.json [--jobs N] [--only runtime|game|link] [--split]
```

The config names the toolchain and your dump's recompiled inputs. It compiles and links with Zig's clang and lld, the PS5 payload SDK and the PS5_Vulkan driver. `--split` makes the RecompStore layout: a title without the game's code, and a separate game package.

See the [builder workflow](.github/workflows/builder.yml), the [performance notes](docs/PS5_60FPS_PLAN.md) and the [original port plan](docs/PS5_PORT_PLAN.md).

</details>

<details>
<summary><b>What's in this repository</b></summary>

| Path | What it is |
| --- | --- |
| [`boot/`](boot/) | Loads and starts the game's code |
| [`horizon/`](horizon/) | The Switch services the game uses, such as saves, controllers, sound and network |
| [`gfx-bridge/`](gfx-bridge/) | Graphics on the PS5's Vulkan driver, Port settings, the setup page, mods and reports |
| [`ps5/build/`](ps5/build/) | Scripts that build the title and the releases |
| [`ps5/builder/`](ps5/builder/) | The Windows builder |
| [`ps5/game-api/`](ps5/game-api/) | Connects the port to the game's code and checks your game files |
| [`ps5/title/`](ps5/title/) | The app's profile, icon and art |
| [`ps5/scripts/`](ps5/scripts/) | Tools for development |
| [`third_party/`](third_party/) | Code from other projects |
| [`docs/`](docs/) | Release notes, what the reports hold and notes on the port |

The other folders are small test programs from the start of the port.

</details>

## Credits

- **Nintendo, Creatures Inc., GAME FREAK and KOEI TECMO GAMES** made Pokémon Pokopia.
- **[Pokopia Recomp](https://github.com/drakolordx7/switch2-recomp)** made the recompiler, runtime and shader tools this port builds on.
- **[Recompia](https://github.com/Dittobyte/Recompia)** and **pokopia-native** made online Link Play. Recompia also runs the relay and made the tools for game 3.0.0.
- **[Modtopia](https://github.com/Dittobyte/modtopia)** made the mod format and the hub.
- **mihawk-99** brought Mesa's RADV [Vulkan driver](https://github.com/mihawk-99/PS5_Vulkan) to the PS5 and made [MihawkGen](https://github.com/mihawk-99/PS5_MihawkGen).
- **[ps5-payload-dev](https://github.com/ps5-payload-dev/sdk)** made the PS5 payload SDK, which this port uses in [mihawk-99's version](https://github.com/mihawk-99/PS5_PayloadSDK).
- **[lsfg-vk](https://github.com/PancakeTAS/lsfg-vk)**, **Eden** and **[PS5_WindWakerHD-Lossless](https://github.com/rimidalv333/PS5_WindWakerHD-Lossless)** made Lossless frame generation possible.
- **[nup](https://github.com/a55uka/nup), [ftpsrv](https://github.com/drakmor/ftpsrv), FSR 1, libvpx, Opus and Zstandard** do the rest.

## License

This project's own code is under [GPL-3.0-or-later](LICENSE). [THIRD_PARTY.md](THIRD_PARTY.md) lists the parts from other projects and their licenses.

## Legal

This is an unofficial fan project. It isn't affiliated with or endorsed by Nintendo, The Pokémon Company, Creatures Inc., GAME FREAK, KOEI TECMO GAMES or Sony. The game's own files aren't included: each player adds them from their own copy. Pokémon Pokopia, its name and its artwork belong to their owners. Rights holders can reach the maintainer by opening an issue. See [LEGAL.md](LEGAL.md).
