@echo off
rem Builds build\LyricDesk.exe with the Visual Studio C++ Build Tools.
setlocal
set "VCVARS="
for %%e in (BuildTools Community Professional Enterprise) do (
  for %%v in (18 2022) do (
    if exist "%ProgramFiles(x86)%\Microsoft Visual Studio\%%v\%%e\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%ProgramFiles(x86)%\Microsoft Visual Studio\%%v\%%e\VC\Auxiliary\Build\vcvars64.bat"
    if exist "%ProgramFiles%\Microsoft Visual Studio\%%v\%%e\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\%%v\%%e\VC\Auxiliary\Build\vcvars64.bat"
  )
)
if not defined VCVARS (
  echo Visual Studio C++ Build Tools not found.
  exit /b 1
)
call "%VCVARS%" >nul 2>nul
cd /d "%~dp0"
if not exist build mkdir build
rc /nologo /fo build\app.res src\app.rc || exit /b 1
cl /nologo /std:c++20 /EHsc /O1 /GL /Gy /MT /W3 /utf-8 /permissive- ^
  /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 /DNTDDI_VERSION=0x0A000000 ^
  /Fobuild\ /Fdbuild\ /Febuild\LyricDesk.exe src\*.cpp build\app.res ^
  /link /SUBSYSTEM:WINDOWS /LTCG /OPT:REF /OPT:ICF /MANIFEST:EMBED /MANIFESTINPUT:src\app.manifest ^
  windowsapp.lib user32.lib gdi32.lib d2d1.lib dwrite.lib winhttp.lib shell32.lib comdlg32.lib ole32.lib advapi32.lib dwmapi.lib windowscodecs.lib comctl32.lib
exit /b %errorlevel%
