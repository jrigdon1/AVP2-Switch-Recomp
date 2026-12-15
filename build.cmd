@echo off
rem Windows starter for build.sh, e.g.   build.cmd avp2 "C:\Games\Aliens vs Predator 2"
setlocal
set "BASH=C:\devkitPro\msys2\usr\bin\bash.exe"
if not exist "%BASH%" (
  echo devkitPro was not found in C:\devkitPro. See README.md, "What you need".
  exit /b 1
)
set "AVP_HERE=%~dp0."
set "AVP_WHAT=%~1"
set "AVP_GAME=%~2"
if "%AVP_GAME%"=="" (
  echo Usage: build.cmd avp2^|ph^|mp "game folder"
  exit /b 2
)
"%BASH%" -lc "cd \"$(cygpath -u \"$AVP_HERE\")\" && ./build.sh \"$AVP_WHAT\" \"$(cygpath -u \"$AVP_GAME\")\""
exit /b %ERRORLEVEL%
