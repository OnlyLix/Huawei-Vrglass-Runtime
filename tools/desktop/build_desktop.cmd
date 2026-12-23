@echo off
rem Build the desktop mode window. One file, no CMake, no runtime.
setlocal
call "%~dp0..\..\build_env.cmd"
if errorlevel 1 exit /b 1
cd /d "%~dp0"
cl /nologo /EHsc /O2 /MD /utf-8 /D_CRT_SECURE_NO_WARNINGS /Fe:hwrx-desktop.exe hwrx-desktop.cpp ^
  user32.lib gdi32.lib dwmapi.lib winmm.lib