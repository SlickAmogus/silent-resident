## Silent Resident: a mod of my [Silent Hill 1 PC port (SH1PC)](https://github.com/SlickAmogus/silent-hill-decomp) combined with the [Resident Evil 1 PC decomp](https://github.com/ecruells/resident-evil-pc-decomp)

This is just an experiment and is not meant to be taken too seriously. It actually has ray tracing as well which is in the main project but not pushed yet. Playing requires game data from both SH and RE.

## How to Play

You play as Jill Valentine with Resident Evil 1's tank controls, guns, inventory, item box, herbs, ink ribbons, menus and death screen, inside Silent Hill's world. The demo starts in the Otherworld hospital (Room 302, a save room) with a flashlight. Every other room has RE zombies alongside the Silent Hill enemies that are already there.

There are two ways to play: download a pre-built release (Windows), or build it yourself.

### Quick start: download a release (Windows)

1. Download `SilentResident_<version>.zip` from the [Releases page](https://github.com/SlickAmogus/silent-resident/releases) and extract it to its own folder. Don't extract it over an SH1PC install.
2. Put the game data in place, as described in [step 3](#3-put-the-data-in-place) below: your Silent Hill disc image goes in `gamedata/`, and the RE1 `USA` folder goes in `gamedata/re1/`.
3. Run `SilentResident_Launcher.exe` and press Play, or run `SilentResident.exe` directly. The launcher checks this repo for updates.

The steps below are for building from source.

### 1. Get the game data

Neither game's data is included in this repo. You need your own copies of both:

- **Silent Hill (USA, PS1)**: a BIN dump of the disc (SLUS-00707).
- **Resident Evil (PC)**: the GOG release works. You need the `USA` folder from its install. In the GOG copy it is at `english/USA`.

### 2. Build

This builds exactly like the main project. On Windows:

1. Install MSYS2 from https://www.msys2.org/, then from an **MSYS2 MinGW x64** shell install the toolchain:
   ```
   pacman -S --needed mingw-w64-x86_64-gcc mingw-w64-x86_64-cmake mingw-w64-x86_64-ninja mingw-w64-x86_64-SDL2 mingw-w64-x86_64-openal mingw-w64-x86_64-libjpeg-turbo
   ```
2. Clone this repo and pull in the submodules:
   ```
   git clone https://github.com/SlickAmogus/silent-resident.git
   cd silent-resident
   git submodule update --init --recursive
   ```
3. Build: run `pc_port\build.bat`. Or build by hand from an MSYS2 MinGW64 shell:
   ```bash
   cd pc_port
   cmake -S . -B build -G Ninja -DSH_BUILD_MAP_DLLS=ON
   cmake --build build
   ```

### 3. Put the data in place

Everything goes next to `SilentResident.exe`: in the extracted release folder, or in `pc_port/build` if you built it:

```
pc_port/build/
  SilentResident.exe
  gamedata/
    Silent Hill (USA).bin      <- your Silent Hill disc image
    re1/
      USA/                     <- the USA folder from Resident Evil PC
        Data/  Effspr/  Enemy/  Item_m2/  Movie/  Players/  Sound/  ...
```

`Movie/capcom.avi` is RE1's Capcom logo, which plays at startup before the Konami logo. It is a Cinepak video, so it needs the optional ffmpeg runtime, the same one the main project uses for replacement movies. Without ffmpeg or the file, the game skips the logo.

If your RE1 files live somewhere else, point `re1_path` in `config.cfg` at the folder that contains `USA`.

### 4. Play

Run `SilentResident.exe`. After the logos you land on the Resident Evil title, which replaces Silent Hill's main menu. Choose **NEW GAME** to go straight into the hospital, or **LOAD GAME** to pick a save. You start in Room 302 with a Beretta, a shotgun, ammo and a green herb. The ink ribbons and more supplies are in the item box. Save at the notebook in the room.

- **Camera:** the default is Silent Hill's classic camera. Press **F9** (or click the right stick) to cycle third person, over the shoulder, first person and back to classic. This lasts for the session and is never saved to your config.
- **Finishing Silent Hill enemies:** stand next to a knocked-down Silent Hill enemy and press fire (without aiming) or action to stamp on it.
- **Zombies:** each room spawns some RE zombies. Save rooms never get any. They grab and bite, so mash directions and buttons to break free. A close shotgun blast can take a head off, and a shotgun aimed low can take their legs and leave them crawling.

### Walkthrough: the Otherworld hospital to the Lisa scene

You start on 3F with the hospital maps already in your inventory. Every item below is used with **USE** in the RE status screen while you stand at the spot.

1. **3F:** pick up the **Plate of Turtle**, the **Plate of Cat** and the **Blood Pack**.
2. **2F:** in the room with the bloodsucker, USE the **Blood Pack** to stop it, then take the **Plate of Hatter**.
3. **1F:** take the **Plate of Queen**.
4. **2F, the plates door:** USE the plates in the order Turtle, Hatter, Cat, Queen. Past the door are the **Disinfecting Alcohol**, the **Lighter** and the **Basement Storeroom Key**. Free up slots first, because there is no item box in the basement.
5. **Basement:** USE the key on the storeroom, push the cabinet, then USE the **Alcohol** and then the **Lighter** on the vines. Take the **Examination Room Key** behind them.
6. **1F:** USE the key on the Examination Room door and go in. The Lisa scene follows.

The elevator connects the floors. The item boxes are in Room 302 and at the 1F save point.

### Custom title screen

Put a PNG at `gamedata/silentresident/title.png`, next to `SilentResident.exe`, and it replaces RE1's title background (`Data/TITLE.PIX` in your RE1 copy). Any size works: it is stretched to the 4:3 title frame, so 640x480 or 1280x960 is a good size. "PRESS ANY BUTTON", the menu and the copyright lines are a separate layer (`Data/t_press.tim`) drawn over it, near the bottom, so keep that area clear. Delete the file to go back to the original.

### Settings (`config.cfg`)

| Key | Default | What it does |
|---|---|---|
| `silentresident` | `1` | `0` turns the whole mod off and plays the regular SH1PC game. |
| `sr_demo` | `1` | New Game starts the Otherworld hospital demo. `0` starts a normal new game as Jill. |
| `sr_zombies` | `3` | Zombies per room, `0` to `8`. `0` turns them off. |
| `re1_path` | `gamedata/re1` | Where to find the Resident Evil `USA` folder. |
| `sr_title` | `1` | `0` skips the Resident Evil title screen. |

Console (`~`, needs `allow_debug_controls = 1`): `sr zombie spawn` puts a zombie in front of Jill, and `sr zombie clear` removes them.

For everything else (controls, options, modding, ray tracing and the rest), see the [main project's README](https://github.com/SlickAmogus/silent-hill-decomp#readme).

## Licensing

Licensing is the same as the main project. The PC port, including the Silent Resident code in `pc_port/src/silentresident/`, is GPL-3.0. The decompiled Silent Hill sources (`src/`, `include/` and so on) are the work of the [silent-hill-decomp](https://github.com/shdecompilations/silent-hill-decomp) contributors, and this project claims no rights to them. See [COPYRIGHT.md](COPYRIGHT.md).

Silent Hill is © Konami and Resident Evil is © Capcom. No game data from either is included, and you need your own legally obtained copies to play.
