@echo off
rem Builds PedWar.asi for Kerosene's ABI 1.2 addon API. No ViceHook SDK or link libraries are needed: the
rem addon only calls the addon API table. Point KEROSENE_INCLUDE at the folder with kerosene_addon.h.
setlocal
cd /d "%~dp0"
echo %CMDCMDLINE% | findstr /I /C:"/c " >nul && set "PAUSE_AT_END=1"
where cl >nul 2>&1 && goto have_cl
set "VCVARS="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto no_vswhere
setlocal EnableDelayedExpansion
for /f "usebackq delims=" %%I in (`""!VSWHERE!" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath"`) do if exist "%%I\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%I\VC\Auxiliary\Build\vcvars64.bat"
endlocal & set "VCVARS=%VCVARS%"
:no_vswhere
if not defined VCVARS (echo Visual Studio's C++ compiler was not found: install "Desktop development with C++", or run this from an x64 Native Tools prompt. & goto fail)
call "%VCVARS%" >nul
where cl >nul 2>&1 || (echo cl.exe is still not available. & goto fail)
:have_cl

rem The World API headers vendored in include\. The addon declares ABI 1.x and feature-detects the World API.
rem Set KEROSENE_INCLUDE to build against a trainer checkout instead.
if "%KEROSENE_INCLUDE%"=="" set "KEROSENE_INCLUDE=%~dp0include"
if not exist "%KEROSENE_INCLUDE%\kerosene_addon.h" (echo Can't find %KEROSENE_INCLUDE%\kerosene_addon.h & goto fail)

cl /nologo /std:c++17 /O2 /W4 /EHsc /MT /LD /utf-8 /D_CRT_SECURE_NO_WARNINGS /I"%KEROSENE_INCLUDE%" src\pedwar.cpp /Fe:PedWar.asi /link /NOLOGO
if errorlevel 1 goto fail
del pedwar.obj src\pedwar.obj PedWar.exp PedWar.lib 2>nul
echo Built PedWar.asi
goto done
:fail
echo Build stopped.
set "FAILED=1"
:done
if defined PAUSE_AT_END pause
if defined FAILED exit /b 1
exit /b 0
