# Aliens vs Predator 2 on the Nintendo Switch

This project turns **your own PC copy** of Aliens vs Predator 2 (2001) into an app for a Nintendo Switch that runs homebrew.
It also works with the expansion Primal Hunt and with the community's Master Server Patch.

**There is no game in here.** No program code, graphics, sounds or levels of the game are included, so please do not ask for them.
The build script reads the files of the game installed on your PC, translates its program code for the Switch, and makes the app on your PC.
**The finished `.nro` contains the translated game: keep it to yourself.** Share the link to this page instead.

This is a fan project. It is not connected to or approved by the owners of the game, its names or its characters, or by Nintendo.

## What works

| | Aliens vs Predator 2 | Primal Hunt | With Master Server Patch 2.4 |
|---|---|---|---|
| Single player on a real Switch | several chapters as Marine and Alien played | started and played for a while | not tried |
| LAN games | work on PC and in an emulator, not tried on a Switch | not tried | joining a local server works on PC and in an emulator, not tried on a Switch |
| Internet servers | no | no | the server list works; playing is not tried, and servers may refuse a Switch |
| On-screen keyboard | new, not tried on a Switch | new, not tried on a Switch | new, not tried on a Switch |

The graphics settings menu and the chat box are left out on purpose.

## What you need

- A Nintendo Switch with homebrew (Atmosphère and the Homebrew Menu), and room on the SD card for the game folder.
- The game, installed on a PC:
  - Aliens vs Predator 2, version **1.0.9.6** (the last official update), and/or
  - Primal Hunt, version **1.0.2.2**. It also needs Aliens vs Predator 2 on the SD card.
  - For multiplayer with PC players: a second copy of the AVP2 folder with the Master Server Patch 2.4 installed. Keep it apart from the copy used for `avp2`.
- Start the game once on the PC and create a player profile, so its settings files exist.
- A Windows PC with [devkitPro](https://devkitpro.org/wiki/Getting_Started) (choose "Switch Development" in the installer). Then open the "MSYS2" window
  that came with devkitPro and run:

      pacman -S --needed switch-dev gcc make

  Linux and macOS should work with devkitPro's `switch-dev` group, `make` and a C++17 compiler, but nobody has tried it.

## Build

1. Download this project (green "Code" button, "Download ZIP") and unpack it to a short path **without spaces**, for example `C:\avp2-switch`.
2. Open a Command Prompt in that folder and run the line for your game, with your own game folder:

       .\build.cmd avp2 "C:\Games\Aliens vs Predator 2"
       .\build.cmd ph "C:\Games\Primal Hunt"
       .\build.cmd mp "C:\Games\AVP2 with Master Server Patch"

   On Linux: `./build.sh avp2 "/path/to/game"`.
3. The first time takes several minutes or more, depending on the PC. The result is `out\avp2.nro`, `out\avp2ph.nro` or `out\avp2mp.nro`.

If the script says a file "is another version", your game is not at the version listed above.
If the compiler itself crashes ("Segmentation fault"), run `set JOBS=2` and then the same line again.

## Put it on the Switch

| Copy | to the SD card |
|---|---|
| the `.nro` from `out` | `/switch/` |
| everything inside your AVP2 folder | `/avp2/` |
| everything inside your Primal Hunt folder | `/avp2ph/` |
| from the patched folder: `lithtech.exe`, `d3d.ren`, `ltmsg.dll`, `autoexec.cfg`, `AVP2P5.REZ` and the folder `Profiles` | `/avp2mp/` (needs `/avp2/` too) |

Start the Homebrew Menu by holding **R** while opening an installed game. Started from the album, there is not enough memory.
If a file is missing, the app says which one.

## Controls

Left stick: move. Right stick: look. ZR: fire. ZL: second fire. X: jump. Y: reload. L: use. R: next weapon. Left stick click: duck.
Right stick click or touch screen: vision mode. A: confirm. B or +: menu / back. -: score. D-pad: arrow keys.
In menus the right stick moves a pointer and ZR clicks; tapping clicks too, except on a screen corner or the middle that `controller.txt` gives a key (TOUCH_TOPLEFT ... TOUCH_CENTER): that presses the key, in menus and in levels.

The coloured flash when you take damage is dimmed to a quarter of the original strength. To change that, put `AVP2_FLASH=n` on a line of its own in `switch_args.txt` in the game's folder: 0 = no flash, 100 = the original.

After the first start, `controller.txt` in the game's folder on the SD card lists all buttons and can be edited. The buttons stand for keys of the PC game,
so the game's own key settings count as well.

## Updates

Download the new version, unpack it over the old folder (keep `work`, it saves time) and run the same build line again. Copy the new `.nro` to the SD card.
Saves, profiles and the game's files stay as they are. `CHANGELOG.md` lists what changed.

## Report a problem

Open an issue with what you did, what happened, and the log file from the SD card: `/avp2/avp2_log.txt`, `/avp2ph/avp2ph_log.txt` or `/avp2mp/avp2mp_log.txt`.
It is overwritten at every start, so copy it right after the problem. Look through it first: after a network game it can contain addresses.
Please never attach `.nro` files, `.rrd` captures, game files or anything from the `work` folder except `compile.txt`. They contain parts of the game.

## Questions

**Can you send me the `.nro` or the game?** No.

**What about the Master Server Patch?** It is made by other people and not included. This project does not change its checks and does not imitate a PC's hardware ID.

How it works inside: [docs/TECHNICAL.md](docs/TECHNICAL.md).

## Thanks

- [AVP2-Reconstructed](https://github.com/lemiur/AVP2-Reconstructed): where functions start in `lithtech.exe` (`data/avp2_functions.txt`, addresses only)
- [minimp3](https://github.com/lieff/minimp3) by lieff (CC0), included in `third_party`
- devkitPro, libnx and deko3d
- the avpunknown.com community, which keeps the game and its servers alive
