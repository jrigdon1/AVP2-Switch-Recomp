#!/usr/bin/env bash
# Builds the Switch app from YOUR OWN copy of the game. See README.md.
#   ./build.sh avp2 <game folder>      Aliens vs Predator 2 (1.0.9.6)                    -> out/avp2.nro
#   ./build.sh ph   <game folder>      Primal Hunt (1.0.2.2)                              -> out/avp2ph.nro
#   ./build.sh mp   <game folder>      AVP2 with the Master Server Patch 2.4 installed    -> out/avp2mp.nro
# JOBS=n: compilers at the same time (default: up to 6). Run it again after an update: only what changed is built.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd); START=$PWD; cd "$HERE"
die() { echo; echo "STOPPED: $*" >&2; exit 1; }
[ $# -eq 2 ] || { sed -n '2,6s/^# \{0,1\}//p' "$0"; exit 2; }
WHAT=$1; GAME=$2; case $GAME in /*|?:*) ;; *) GAME=$START/$GAME ;; esac
case $HERE in *\ *) die "this folder's path has a space in it ($HERE). Move it, for example to C:\\avp2-switch" ;; esac
[ -d "$GAME" ] || die "there is no folder \"$GAME\""

# --- tools
export DEVKITPRO=${DEVKITPRO:-/opt/devkitpro}
[ -d "$DEVKITPRO" ] || DEVKITPRO=/opt/devkitpro
for t in "$DEVKITPRO/devkitA64/bin/aarch64-none-elf-gcc" "$DEVKITPRO/tools/bin/uam" "$DEVKITPRO/tools/bin/elf2nro"; do
  [ -x "$t" ] || [ -x "$t.exe" ] || die "devkitPro is missing or incomplete ($t). Install its \"switch-dev\" group, see README.md."
done
command -v make >/dev/null || die "\"make\" is missing, see README.md."
if [ -z "${CXX:-}" ]; then
  for c in g++ clang++ /c/msys64/ucrt64/bin/g++.exe /c/msys64/mingw64/bin/g++.exe; do command -v "$c" >/dev/null 2>&1 && { CXX=$c; break; }; done
fi
[ -n "${CXX:-}" ] || die "no C++ compiler for this PC was found. In the devkitPro MSYS2 window run: pacman -S gcc"
case $CXX in /*) PATH=$(dirname "$CXX"):$PATH ;; esac
JOBS=${JOBS:-$(n=$(nproc 2>/dev/null || echo 4); [ "$n" -gt 6 ] && n=6; echo "$n")}

# --- what each game is made of: fingerprints of the files this version was written for
EXE_AVP2=62c8f98091187909df0edfb062b0ed4abd09c7c4af75991c0a2bae713087b0be
D3D_AVP2=108d4e9083cffa97dbe9ae8d7d1c38f1179b9d7d627a11c0cc6483a48349226c
OBJ_AVP2=bad979b96acefea404de1cfae87a342dce8f31171bf5af976c67d3fd649da16c
case $WHAT in
  avp2) TITLE="Aliens vs Predator 2 1.0.9.6"; NRO=avp2; FLAG=; EXE=$EXE_AVP2; D3D=$D3D_AVP2; OBJ=$OBJ_AVP2; CREZ=AVP2DLL.REZ
        CSH=e4f8fa8e1d0e8f8ba49c3433fbccbb32077255b77b8f5182702de493227c2146 ;;
  mp)   TITLE="Aliens vs Predator 2 with Master Server Patch 2.4"; NRO=avp2mp; FLAG=GAME=mp; EXE=$EXE_AVP2; D3D=$D3D_AVP2; OBJ=$OBJ_AVP2; CREZ=AVP2P5.REZ
        CSH=9ca8f929bcb5a07d296202e7de0cceb673fb2aa5696dd4390f9eda0ea354b7b2 ;;
  ph)   TITLE="Primal Hunt 1.0.2.2"; NRO=avp2ph; FLAG=GAME=ph; CREZ=AVP2DLL.REZ
        EXE=042cf0d6f1fa5c4c29b662b43930690dfa34067d315392f7cd76e9bb1b6b2f89; D3D=43b2397164cdfd49b87c3d4af8c17755e13ba48f58fb6fdec98f9d53616109da
        CSH=c2d0a0e06560b84f6d57d9eadf814d4628a48e7ac0333c26cbe89e88463e52e4; OBJ=70ec969758fecde4832cc3acd4b31f0f8e2fd9edb7231a7ba5658b02c121d75a ;;
  *)    die "unknown game \"$WHAT\": use avp2, ph or mp" ;;
esac
W=work/$NRO; mkdir -p work "$W/in" out

echo "== 1/4 tools"
SRC="src/main.cpp src/pe_image.cpp src/func_list.cpp src/decoder.cpp src/cfg.cpp src/lifter.cpp"
newer() { local out=$1; shift; [ -e "$out" ] || return 0; [ -n "$(find "$@" -newer "$out" 2>/dev/null)" ]; }
if newer work/translate.exe src; then "$CXX" -std=c++17 -O2 -static -o work/translate.exe $SRC || die "the translator did not compile"; fi
if newer work/rezget.exe tools; then "$CXX" -std=c++17 -O2 -static -o work/rezget.exe tools/rezget.cpp || die "rezget did not compile"; fi

echo "== 2/4 your game files ($TITLE)"
pick() { local f; f=$(find "$GAME" -maxdepth 1 -iname "$1" | head -1); [ -n "$f" ] || die "\"$GAME\" has no $1. Is it the folder $TITLE is installed in?"; printf '%s' "$f"; }
check() { local s; s=$(sha256sum < "$1"); [ "${s%% *}" = "$2" ] || die "$3 is another version than the one this project was written for ($TITLE).
Install the official updates (README.md, \"What you need\") and try again. Yours: ${s%% *}"; }
f=$(pick lithtech.exe); cp "$f" "$W/in/lithtech.exe"; f=$(pick d3d.ren); cp "$f" "$W/in/d3d.ren"
f=$(pick "$CREZ"); work/rezget.exe "$f" get CSHELL.DLL "$W/in/cshell.dll" || die "could not read $CREZ"
f=$(pick AVP2DLL.REZ); work/rezget.exe "$f" get OBJECT.LTO "$W/in/object.lto" || die "could not read AVP2DLL.REZ"
check "$W/in/lithtech.exe" $EXE "lithtech.exe"; check "$W/in/d3d.ren" $D3D "d3d.ren"
check "$W/in/cshell.dll" $CSH "the cshell.dll in $CREZ"; check "$W/in/object.lto" $OBJ "the object.lto in AVP2DLL.REZ"

echo "== 3/4 translating the game's program code (a few minutes)"
SEEDS=; [ "$WHAT" = ph ] || SEEDS="--csv data/avp2_functions.txt"
# same(from, to): copy what differs and drop what is gone, so that unchanged files keep their date and are not compiled again
same() {
  local a=$1 b=$2 f; mkdir -p "$b"
  (cd "$a" && find . -type f) | while read -r f; do cmp -s "$a/$f" "$b/$f" || { mkdir -p "$(dirname "$b/$f")"; cp "$a/$f" "$b/$f"; }; done
  for f in "$b"/recomp_*.c; do [ -e "$f" ] && [ ! -e "$a/${f##*/}" ] && rm -f -- "${b:?}/${f##*/}"; done; return 0
}
lift() {
  local in=$1 out=$2 key; shift 2
  key=$(cat work/translate.exe "$W/in/$in" data/avp2_functions.txt | sha256sum)
  if [ "$(cat "$W/$out.key" 2>/dev/null)" != "$key" ]; then
    work/translate.exe "$W/in/$in" "$@" --scan-data-ptrs --lift "$W/new_$out" > "$W/$out.txt" 2>&1 || { tail -5 "$W/$out.txt"; die "translating $in failed"; }
    same "$W/new_$out" "$W/$out"; rm -f -- "${W:?}/new_$out"/recomp_*; echo "$key" > "$W/$out.key"
  fi; echo "   $in"
}
lift lithtech.exe exe $SEEDS --scan-prologues
lift cshell.dll cshell --rebase 11000000 --lift-module cshell.dll
lift object.lto object --rebase 12000000 --lift-module object.lto
lift d3d.ren d3d --rebase 13000000 --lift-module d3d.ren

echo "== 4/4 compiling for the Switch with $JOBS jobs (10 to 60 minutes the first time)"
T=work/tree; for d in runtime switch third_party; do same $d $T/$d; done; cmp -s VERSION $T/VERSION || cp VERSION $T/VERSION
P="$HERE/$W"
compile() { make -C $T/switch/game -j"$1" $FLAG "LIFTED=$P/exe" "MODULES=$P/cshell $P/object $P/d3d" > "$W/compile.txt" 2>&1; }
if ! compile "$JOBS"; then
  if grep -qiE "segmentation fault|internal compiler error" "$W/compile.txt"; then echo "   the compiler crashed; going on with 2 jobs"; compile 2 || compile 1 || BAD=1; else BAD=1; fi
  [ -z "${BAD:-}" ] || { grep -iE "error|undefined" "$W/compile.txt" | head -10; die "compiling failed; the full text is in $W/compile.txt"; }
fi
cp "$T/switch/game/$NRO.nro" "out/$NRO.nro"
echo; echo "DONE: out/$NRO.nro (version $(cat VERSION))"
echo "This file contains the game's program code: it is for you only, do not pass it on."
echo "Next: README.md, \"Put it on the Switch\"."
