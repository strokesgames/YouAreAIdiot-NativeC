@echo off
setlocal
cd /d "%~dp0"

where cl >nul 2>nul && goto build
set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
for /f "delims=" %%i in ('vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath') do set "VS=%%i"
if not defined VS (echo Visual Studio C++ build tools were not found. & exit /b 1)
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul

:build
if not exist build mkdir build
rc /nologo /fo build\idiot.res idiot.rc || exit /b 1
cl /nologo /std:c17 /W4 /O2 /MT /Fobuild\ /Feidiot.exe idiot.c build\idiot.res /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED || exit /b 1
echo Built %~dp0idiot.exe
