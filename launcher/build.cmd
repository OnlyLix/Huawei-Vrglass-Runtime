@echo off
rem Build OpenXR.exe, the root-level direct OpenXR launcher.
setlocal
call "%~dp0..\build_env.cmd"
if errorlevel 1 exit /b 1
cd /d "%~dp0"
cl /nologo /O2 /W3 /utf-8 /DUNICODE /D_UNICODE /Fe:OpenXR.exe OpenXR.c ^
  user32.lib shell32.lib