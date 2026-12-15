// What differs between the two games: the default build is Aliens vs Predator 2 (lithtech.exe 1.0.9.6), -DGAME_PH is the expansion Primal Hunt
// (1.0.2.2). Primal Hunt's four modules are other builds of the same code, so everything tied to a guest address is listed here.
// The linker's --wrap names (runtime/Makefile.host, switch/game/Makefile) must match WRAP_* below.
#ifndef RT_GAME_H
#define RT_GAME_H
#ifdef GAME_PH
#define GAME_TITLE "Primal Hunt"
#define GAME_VERSION "1.0.2.2"
#define GAME_STAMP 0x3ce847f4u                  /* PE time stamp of its lithtech.exe */
#define GAME_NEED "AVP2X.REZ", "AVP2L.REZ", "AVP2DLL.REZ"
#define GAME_FILE "avp2ph"                       /* avp2ph.nro, avp2ph_log.txt, folder sdmc:/avp2ph */
#define GAME_SHARED "sdmc:/avp2"                 /* AVP2's own archives are taken from here when they are not in the game's folder */
/* the last archive wins: AVP2's data first, then the expansion's */
#define GAME_REZ "AVP2.REZ", "SOUNDS.REZ", "ALIEN.REZ", "MARINE.REZ", "PREDATOR.REZ", "MULTI.REZ", "AVP2P.REZ", "AVP2P1.REZ", "AVP2X.REZ", "AVP2L.REZ", "AVP2DLL.REZ", "DIALOGUE.REZ"
#define GA_SOLID 0x0040e250u
#define GA_FILL 0x0040fb60u
#define GA_LOCKSCREEN 0x1301e80du
#define GA_CHANGE_INTENSITY 0u                   /* not looked up: only the AVP2_MUSTEST test hook uses it */
#define GA_AHEAD_SURF 0x004173a7u
#define WRAP_LIGHT(p) p##f_0042eca0
#define WRAP_OBJECTS(p) p##f_00419fa0
#define WRAP_ADDITEM(p) p##f_11006fd0
#define WRAP_COMMAND(p) p##f_1107fac0
#define WRAP_EDITDRAW(p) p##f_1114ab20
#define WRAP_TINT(p) p##f_11067f80
#define GA_EDITOFS 8                             /* its text fields have two more members before the text */
#elif defined(GAME_MP)
/* AVP2 with the community's Master Server Patch 2.4: the same lithtech.exe and d3d.ren, other game code (cshell.dll / object.lto of AVP2P5.REZ) */
#define GAME_TITLE "AvP2 Multiplayer (Master Server Patch)"
#define GAME_VERSION "1.0.9.6"
#define GAME_STAMP 0x3cbcdc64u
#define GAME_NEED "AVP2P5.REZ"
#define GAME_FILE "avp2mp"
#define GAME_SHARED "sdmc:/avp2"
#define GAME_REZ "AVP2.REZ", "AVP2L.REZ", "AVP2DLL.REZ", "SOUNDS.REZ", "ALIEN.REZ", "MARINE.REZ", "PREDATOR.REZ", "MULTI.REZ", "AVP2P1.REZ", "AVP2P5.REZ"
#define GA_SOLID 0x0040d4c0u
#define GA_FILL 0x0040ed30u
#define GA_LOCKSCREEN 0x1301dc1du
#define GA_CHANGE_INTENSITY 0x004489d0u
#define GA_AHEAD_SURF 0x0041544bu
#define WRAP_LIGHT(p) p##f_0042bd00
#define WRAP_OBJECTS(p) p##f_00417de0
#define WRAP_CLIENT(p) p##f_00472510
#define WRAP_ADDITEM(p) p##f_11006b70
#define WRAP_COMMAND(p) p##f_1107ca50
#define WRAP_EDITDRAW(p) p##f_1113e3e0
#define WRAP_TINT(p) p##f_11064390
#define GA_EDITOFS 0
#define WRAP_PACKEND(p) p##f_00434290            /* the call after each object event of a server message (hook_menu.c) */
#else
#define GAME_TITLE "Aliens vs Predator 2"
#define GAME_VERSION "1.0.9.6"
#define GAME_STAMP 0x3cbcdc64u
#define GAME_NEED "AVP2.REZ", "AVP2L.REZ", "AVP2DLL.REZ", "SOUNDS.REZ", "ALIEN.REZ", "MARINE.REZ", "PREDATOR.REZ"
#define GAME_FILE "avp2"
#define GAME_REZ "AVP2.REZ", "AVP2L.REZ", "AVP2DLL.REZ", "SOUNDS.REZ", "ALIEN.REZ", "MARINE.REZ", "PREDATOR.REZ", "MULTI.REZ", "AVP2P1.REZ"
#define GA_SOLID 0x0040d4c0u                     /* cis_DrawSurfaceSolidColor */
#define GA_FILL 0x0040ed30u                      /* cis_FillRect */
#define GA_LOCKSCREEN 0x1301dc1du                /* return address of the Lock call in d3d.ren's LockScreen */
#define GA_CHANGE_INTENSITY 0x004489d0u          /* CLTDirectMusicMgr::ChangeIntensity */
#define GA_AHEAD_SURF 0x0041544bu                /* return address of the UpdateObjects call before UpdateSurfaceEffects */
#define WRAP_LIGHT(p) p##f_0042bd00              /* MainWorld::UpdateLightAnimPolies */
#define WRAP_OBJECTS(p) p##f_00417de0            /* CClientMgr::UpdateObjects */
#define WRAP_CLIENT(p) p##f_00472510             /* sm_UpdateClientInWorld */
#define WRAP_ADDITEM(p) p##f_11006be0            /* CBaseFolder: add a large text item */
#define WRAP_COMMAND(p) p##f_1107a9a0            /* cshell OnCommandOn */
#define WRAP_EDITDRAW(p) p##f_11128800           /* CLTGUIEditCtrl::Render */
#define WRAP_TINT(p) p##f_11063b30               /* screen flash (damage, explosions): handle, colour, place, range, times */
#define GA_EDITOFS 0
#endif
#define GAME_DIR "sdmc:/" GAME_FILE
#endif
