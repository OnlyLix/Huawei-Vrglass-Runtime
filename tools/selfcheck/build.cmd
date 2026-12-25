@echo off
rem Build hwrx-selfcheck: the one-file report every issue needs.
setlocal
call "%~dp0..\..\build_env.cmd"
if errorlevel 1 exit /b 1
cd /d "%~dp0"
cl /nologo /O2 /W3 /utf-8 /DUNICODE /D_UNICODE /MT /Fe:hwrx-selfcheck.exe /Fo:hwrx-selfcheck.obj /Tc hwrx-selfcheck.c ^
  d3d11.lib dxgi.lib bcrypt.lib advapi32.lib user32.lib gdi32.lib version.lib shell32.lib ^
  /link /SUBSYSTEM:WINDOWS
