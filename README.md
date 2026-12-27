# Pokémon Pokopia on PS5

Unofficial, fan-made PS5 port of Pokémon Pokopia, built on the static recompilation from
[Pokopia Recomp](https://github.com/drakolordx7/pokopia-recomp). The Windows builder creates a PS5
homebrew title from your own copy of the game. See [LEGAL.md](LEGAL.md).

[Download the latest release](https://github.com/CallMeBrado/Pokopia-PS5-Recomp/releases/latest): the builder is
`PokopiaPS5Builder-<version>.exe`, and the release notes list what changed.

![Pokopia title screen on PS5 with the PlayStation Edition banner and Cross button prompt](docs/screenshots/title-screen.webp)

## Features

- Gameplay with save and load support, at **60 FPS** in busy areas of the game world, including towns
  full of Pokémon and grassy fields.
- **120 Hz video output** on compatible displays and a selectable **30 FPS, 60 FPS, or Uncapped** frame
  rate. Uncapped lets the game world run above 60 FPS (about 68 FPS in a busy town on a 120 Hz display);
  story scenes, menus and loading screens stay at 60 FPS, which they were made for.
- **Frame generation** (optional, off by default): a generated frame between every two real ones, so the
  60 FPS cap is shown as 120 and the 30 FPS cap as 60. It needs FSR 1 and a display at least twice as fast
  as the cap, and pauses on loading screens so they stay quick.
- **One save per PS5 profile**, and photos from the game's album saved to the PS5's **Media Gallery**.
- **DualSense controls** with rumble (High, Medium or Low), PlayStation button prompts, and a light bar
  that changes color during supported Pokémon conversations. Text entry uses an on-screen keyboard.
- **Pokémon sounds on the DualSense speaker**: a Pokémon's cry when you talk to it, the chime when you
  start talking, and the call when a Pokémon wants your attention play from the controller instead of the
  TV. Volume or Off in Port settings.
- **FSR 1 or bilinear upscaling**, adjustable FSR sharpness, and optional FPS and debug overlays.
- **Online Link Play**: visit and host islands over the internet, with other PS5 players and with
  [Recompia](https://github.com/Dittobyte/Recompia) players on PC (see [Link Play online](#link-play-online)).
- **DLC**: the Expansion Pass from your own decrypted `.nsp`, installed in Port settings (see [DLC](#dlc)).
- **Render resolution** of 720p, 900p, 1080p (the game's native size), 1296p or an experimental 1440p.
  1296p is the sharpest setting that holds 60 FPS outdoors; 1440p runs at about 55 FPS there.
- **Standalone Windows builder** with automatic home-screen icon selection, a built-in fallback, and
  a custom image option. Export a folder, an exFAT image, a UFS2 image, or upload directly to the PS5 over FTP.

![Outdoor gameplay on PS5 with PlayStation button prompts](docs/screenshots/outdoor-gameplay.webp)

## Install and run

**From RecompStore (no PC needed):** install **Pokopia (PS5)** from RecompStore. It contains the
port and the translated game code, but none of the game's files: you add those from your own dump
(see the requirements below).

The easiest way to add them: start the game. Without game files it opens a setup screen with a web
address (for example `http://192.168.1.20:8080`). Open that address in a browser on a computer on the
same network and send your `.nup`, or the `exefs` and `romfs` folders from `updates/655360`. The same
page takes your DLC `.nsp` and a save (the folder with `G00`, `S00` and `B00`, and `E00` from game 3.0.0). When the files are in,
press **Restart game** on the TV. Uploads go through the console's FTP server, which the game starts
for the setup if none is running.

Other ways: copy your dump's `updates/655360/exefs` and `updates/655360/romfs`
folders to a USB drive, then pick them in RecompStore > Pokopia (PS5) > Your game files. Or copy
both folders by FTP into `/data/homebrew/PPSA94011/game/`, so you have `game/exefs/main` and
`game/romfs/LI_C0_R.IDX`. The first start checks your files are the right version. Store updates
keep them.

If a scene draws something invisible or missing, the port may lack one of the game's shaders: it
saves the shader to `/data/pokopia/debug/missing/`. Attach that folder to an issue so the next
release can include it.

To build the whole title yourself instead, follow the steps below.

### 1. Check the requirements

- **Windows 10 or 11, 64-bit.** Allow about 45 GB of free space for temporary files on an NTFS drive,
  plus space for the exports you select. The finished title folder is about 15 GB. The first build
  needs an internet connection to download build tools.
- **Your own Pokémon Pokopia 2.0.1 or 3.0.0 dump.** Select the directory that contains
  `base` and `updates` (or a folder that holds `exefs` and `romfs`), or pick a `.nup` package with **.nup...**
  (the builder extracts it first, so allow as much free space again as the `.nup`). The update's `exefs` should contain
  the decrypted NSOs, and `romfs` should contain the extracted files, including `LI_C0_R.IDX`.
- **A PS5 already set up for homebrew**, with etaHEN and ShadowMountPlus available. See the
  [ShadowMountPlus scan paths and image formats](https://github.com/PSBrew/ShadowMountPlus#scan-paths).

The dump should use this folder layout.

```text
Pokopia dump/
├── base/
└── updates/
    └── 655360/
        ├── exefs/
        └── romfs/
```

### 2. Run the Windows builder

1. Download `PokopiaPS5Builder-<version>.exe` from the latest release and double-click it. It unpacks its supporting
   files the first time you open it.
2. Select your **Pokopia dump** and a **Local output folder**. Choose an NTFS location under
   **Temporary files** if you want the build to use a different drive.
3. Choose your export under **Export as**. Leave the icon set to **Automatic** to use the icon from
   your dump if available, or select **Choose…** to use your own image.
4. Select **Build**. The first build usually takes one to three hours, mostly to translate shaders.
   If you select **Stop**, use the same folders and select **Build** to resume. Use **Keep the
   intermediate files** to speed up later rebuilds.

### 3. Install the result and launch it on PS5

- **Folder.** Copy the entire `PPSA94010` folder to `/data/homebrew/` so `eboot.bin` is at
  `/data/homebrew/PPSA94010/eboot.bin`.
- **exFAT or UFS2 image.** Copy `PPSA94010.exfat` or `PPSA94010.ffpkg` to a ShadowMountPlus scan
  location, such as the root of a USB drive connected to the console.
- **FTP.** Start the FTP server on your PS5 and enter the console's IP address in the builder before
  selecting **Build**. Use `IP:port` if your server uses a port other than `2121`. The builder
  uploads the title to `/data/homebrew/PPSA94010`.

Run ShadowMountPlus with your homebrew environment active. Once the title appears, launch Pokopia
from the PS5 home screen.

### Update an existing installation

Close the game, rebuild it with the latest Windows builder, and install the rebuilt output. For a
folder or FTP update, move the old `PPSA94010` folder outside the scanned locations first. FTP
requires the destination to be free. For an image update, replace the old image in your scan location.
Saves are stored separately at `/data/pokopia/save-r40`, one folder per PS5 profile in `profiles/<user id>` (its
`profile.txt` names the profile). A save copied to `save-r40/account` moves to the next profile without a save that
starts the game. Back up that directory before updating.

If **Data folder** is set to the game's folder (see [Port settings](#port-settings)), saves are in `pokopia-data` inside
the game's folder instead. Move `pokopia-data` into the new game folder when you replace the old one, and don't delete
the old one before that. Updates from RecompStore leave it in place.

Photos saved with "Save to Console Album" in the game go to the PS5's Media Gallery, with a JPEG copy in
`/data/pokopia/screenshots`.

## Port settings

Hold the DualSense touchpad for about one second to open **Port settings**; the game doesn't see the
hold. A quick tap goes to the game when you let go (the camera, for example). The port menu lets you switch between PlayStation, Nintendo and Xbox prompts, use Circle or Cross
for confirm, set the controller speaker's volume (or turn it off) and the vibration strength, adjust the frame limit and upscaler, turn frame generation on or off, pick the render resolution, toggle the FPS and
debug overlays, turn online Link Play and anonymous reports on or off, and install DLC. A new render
resolution applies the next time the game starts. **Updates** shows whether a newer version is out and, if so, its patch notes. The
port saves these options at `/data/pokopia/port-settings.ini`.

**Save backups** (System tab) goes back to an earlier save. The port copies your save when the game starts and every half
hour while you play, and keeps the three newest copies plus one a day for four earlier days. Pick one with Left and
Right, then confirm: the game restarts with it, and your save as it was becomes a backup too. The copies are in the
`backups` folder of your profile's save.

**Emulator save** (Game tab) copies your Pokopia save from Mariachii or ProsperoEden on the same PS5. With several saves,
pick one with Left and Right, then confirm: the game restarts with it, and your save as it was becomes a backup. The
emulator's save is only read, never changed. The setup screen offers the same with Triangle, and the game asks the
first time you start it without a save. A save from game 3.0.0 does not work with 2.0.1 game files.

**Data folder** (System tab) sets where the port keeps your saves, settings, mods, DLC and screenshots: `/data/pokopia` on
the console, or `pokopia-data` in the game's own folder, so they are on the same drive as the game. Changing it restarts
the game and copies them over. The copy in the old place stays as a backup, and anything already in the new place moves
to a `replaced-` folder there. Game files in `/data/pokopia/game` are not copied: the game goes on reading them from the
console until you move that folder into `pokopia-data` by FTP. Deleting the game also deletes `pokopia-data`. Saves belong
to a PS5 profile, so on another console the game may not find them by itself.

## Link Play online

The game's **Link Play** works over the internet, and it is **cross-play with
[Recompia](https://github.com/Dittobyte/Recompia) on PC**: PS5 and PC players see the same rooms and can
visit each other's islands. Both go through Recompia's public relay (used with its author's
[permission](https://github.com/Dittobyte/Recompia/issues/1180)), so there is nothing to set up on your
router: no port forwarding, no IP addresses.

It is on by default. **Port settings > Link Play** shows **Internet**; set it to **Off** to keep Link Play
from going online.

**Host your island**

1. In the game, open Link Play and host as usual.
2. The PS5 opens a room on the relay. Anyone can find it with the game's search, unless you set a
   **Link Code** in the game: then the room is private and only players who enter that code can join.

**Visit someone**

1. In the game, open Link Play and search (or enter the host's Link Code for a private room).
2. Open rooms appear in the list, from PS5 and PC alike. Pick one to join.

**Requirements**

- Everyone needs the same game version: **Pokopia 2.0.1 (update 655360) or 3.0.0**. Players on different
  versions can't join each other.
- Everyone needs the same gameplay mods, or none, on PS5 and PC alike: rooms only show to players whose game
  version and gameplay mods match. Mods that change only how the game looks or sounds don't matter.
- A room you can't see usually means nobody with a matching game is hosting a public room at the moment.

## DLC

The Expansion Pass works with your own dump of it, a **decrypted** `.nsp` (for example
`Pokopia DLC [0400A3A01EE4D001].nsp`):

Send it from the setup page (above), or:

1. Copy the `.nsp` by FTP to `/data/pokopia/dlc/` on the PS5 (create the folder if it is missing).
2. In the game, open **Port settings**, choose **DLC** and press the confirm button. The port checks the file
   and installs the add-on; an encrypted `.nsp`, or one for another game, is refused with a message.
3. Restart the game. **DLC** in Port settings then shows how many add-ons are installed, and you can delete
   the `.nsp`.

![In-game Port settings menu with controls for prompts, frame rate, upscaling, and overlays](docs/screenshots/port-settings.webp)

## Anonymous reports

**The port sends anonymous reports by default** to help find and fix problems: whether the game is
loading or being played, the port version, which console model and system software it runs on, the
port's own log, and a small screenshot every few minutes, taken silently. The maintainer can also watch a game live:
the port sends pictures only while someone is watching, and they are never saved. Reports carry a random ID made on your console, nothing that identifies you,
your console or your account, and the server keeps no IP addresses. To turn them off, open **Port
settings** and set **Send anonymous logs** to **Off**. Details: [docs/TELEMETRY.md](docs/TELEMETRY.md).

## Developer build

The port runs locally recompiled game code on the PS5 CPU. The [Horizon service layer](horizon/)
implements the Switch services the game uses, and the [NVN-to-Vulkan bridge](gfx-bridge/) replays
commands on the PS5 [RADV driver](https://github.com/mihawk-99/PS5_Vulkan).

The build runs natively on Windows, with no WSL: [`winbuild.py`](ps5/build/winbuild.py) compiles and
links the title with Zig's bundled clang and lld, the PS5 payload SDK and the PS5_Vulkan RADV archive.
The Windows builder runs it for you and downloads those tools on its first build. To run it by hand:

```text
python ps5/build/winbuild.py --config winbuild.json [--jobs N] [--only runtime|game|link] [--split]
```

The config names the toolchain and your own dump's recompiled inputs. `--split` builds the RecompStore
layout: a runtime-only title and a separate game package. Frame generation uses
[MihawkGen](https://github.com/mihawk-99/PS5_MihawkGen) (`third_party/mihawkgen`).

See the [builder workflow](.github/workflows/builder.yml), [performance notes](docs/PS5_60FPS_PLAN.md),
and [original port plan](docs/PS5_PORT_PLAN.md) for details.

## License

GPL-3.0-or-later. See [LICENSE](LICENSE) and [third-party licenses](THIRD_PARTY.md).
