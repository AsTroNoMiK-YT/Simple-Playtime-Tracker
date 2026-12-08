@echo off
setlocal

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo Visual Studio Installer was not found. Install Visual Studio 2022 with Desktop development with C++.
  exit /b 1
)

for /f "usebackq tokens=*" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%I"
if not defined VSROOT (
  echo No Visual Studio installation with the C++ x64 tools was found.
  exit /b 1
)

call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1

if not exist build_obj mkdir build_obj

cl /nologo /c /MT /O2 /W3 /Fobuild_obj\ ^
  third_party\minhook\src\buffer.c ^
  third_party\minhook\src\hook.c ^
  third_party\minhook\src\trampoline.c ^
  third_party\minhook\src\hde\hde64.c
if errorlevel 1 exit /b 1

cl /nologo /c /MT /EHsc /O2 /W3 /std:c++17 /DUNICODE /D_UNICODE /Fobuild_obj\ ^
  playtime_state.cpp ^
  hud_painter.cpp ^
  d3d12_overlay.cpp ^
  playtime.cpp
if errorlevel 1 exit /b 1

link /nologo /DLL /OUT:playtime.dll ^
  build_obj\buffer.obj ^
  build_obj\hook.obj ^
  build_obj\trampoline.obj ^
  build_obj\hde64.obj ^
  build_obj\playtime_state.obj ^
  build_obj\hud_painter.obj ^
  build_obj\d3d12_overlay.obj ^
  build_obj\playtime.obj ^
  kernel32.lib user32.lib gdi32.lib gdiplus.lib
if errorlevel 1 exit /b 1

echo Built playtime.dll v2.0 for x64.
