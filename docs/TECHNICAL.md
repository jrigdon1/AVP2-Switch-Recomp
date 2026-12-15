# How it works

1. `tools/rezget.cpp` takes `cshell.dll` and `object.lto` out of the game's archives. `lithtech.exe` and `d3d.ren` are ordinary files. `build.sh` checks the
   SHA-256 of all four, because the function and hook addresses only fit these versions.
2. `src/` is a static recompiler: it reads x86 PE files, finds the functions (calls, data pointers, prologues, jump tables, plus `data/avp2_functions.txt`) and
   writes one C function per original function (`f_<address>(CPU*)`). The modules are placed at fixed addresses: cshell 0x11000000, object 0x12000000,
   d3d.ren 0x13000000.
3. `runtime/` stands in for Windows: PE loader and memory, imports, files, windows and messages, registry, threads, DirectInput, sound, music, fonts, sockets,
   and DirectDraw / Direct3D 7. `rt_game.h` holds everything that differs between the three games. `hook_menu.c` changes menus with the linker's `--wrap`.
4. `switch/` is the Switch side: the deko3d back end and shaders, sound output, controller, touch, on-screen keyboard, start-up check, log.

## A PC build for testing

With MSYS2 UCRT64 (gcc, make), after `build.sh avp2` has translated the game:

    W=$PWD/work/avp2
    make -f runtime/Makefile.host -j6 BUILD=_avp2 LIFTED=$W/exe "MODULES=$W/cshell $W/object $W/d3d"

Add `GAME=ph` or `GAME=mp` for the others. Run it on a copy of the game folder: settings and saves are written there.

Useful settings (environment variables on PC, `NAME=VALUE` lines in `switch_args.txt` on the Switch): `AVP2_FRAMES=n` stop after n frames,
`AVP2_SHOT=n,n` save pictures, `AVP2_KEYS=...` press keys or click, `AVP2_TEXT=...` answer text fields, `AVP2_TOUCH=frame:x/y*frames,...` play touches (Switch).

## Tests

`tests/difftest` compares C code compiled natively with the same code translated. `tests/liftdiff` compares two translations of the same program; use it after
changing `src/`. `tests/imports` holds unit tests of the runtime; the command line is at the top of each file.

Translated code must never be committed: `work/` and `out/` are in `.gitignore`.
