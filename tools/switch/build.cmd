@echo off
rem Build hwrx-switch: the OpenXR button that docks onto the official
rem HwPCVR Assistant window without touching the assistant itself.
setlocal
call "%~dp0..\..\build_env.cmd"
if errorlevel 1 exit /b 1
cd /d "%~dp0"
taskkill /f /im hwrx-switch.exe >nul 2>&1
cl /nologo /O2 /W3 /utf-8 /DUNICODE /D_UNICODE /MT /Fe:hwrx-switch.exe /Fo:hwrx-switch.obj /Tc hwrx-switch.c ^
  user32.lib gdi32.lib advapi32.lib shell32.lib ole32.lib ^
  /link /SUBSYSTEM:WINDOWS