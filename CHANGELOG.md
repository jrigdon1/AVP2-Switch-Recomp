# Changes

## 0.3.1
- Fixed a crash in the middle of a level ("rt_call: no guest function ... at 0x1217a8a0" at the end of the log). The translator missed functions whose address the game picks
  with `and` or `add`; three were missing in Aliens vs Predator 2 and three in Primal Hunt. Build again to get the fix: the translation is redone for you

## 0.3.0
First public version.
- Aliens vs Predator 2 1.0.9.6 and Primal Hunt 1.0.2.2: single player
- LAN games in Aliens vs Predator 2 (tested on PC and in an emulator, not on a Switch)
- AVP2 with the Master Server Patch 2.4: server list, joining a server on the local network (tested on PC and in an emulator, not on a Switch)
- On-screen keyboard for text fields (not tested on a Switch)
- `.rez` mods: a line with the archive's name in `/avp2/switch_args.txt`
- The full-screen flash of damage and explosions is dimmed to 25% (`AVP2_FLASH`)
- Touch is switched on again when the console stops reporting it
- Touch-screen corners and the middle that `controller.txt` gives a key press it in menus too (before, a tap in a menu was always a click)
