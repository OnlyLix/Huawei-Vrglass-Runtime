@echo off
rem Build hwrx-watch: the session watchdog (console tool, started hidden).
setlocal
call "%~dp0..\..\build_env.cmd"
if errorlevel 1 exit /b 1
cd /d "%~dp0"
cl /nologo /O2 /W3 /utf-8 /DUNICODE /D_UNICODE /MT /Fe:hwrx-watch.exe /Fo:hwrx-watch.obj /Tc hwrx-watch.c ^
  psapi.lib user32.lib advapi32.lib ^
  /link /SUBSYSTEM:CONSOLE
