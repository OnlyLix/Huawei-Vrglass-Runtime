@echo off
rem Build the panel light-up helper. Needs no CMake and no Python.
setlocal
call "%~dp0..\..\build_env.cmd"
if errorlevel 1 exit /b 1
cd /d "%~dp0"
cl /nologo /O2 /MD /utf-8 /D_CRT_SECURE_NO_WARNINGS /Fe:hwrx-light.exe hwrx-light.c ^
  setupapi.lib hid.lib user32.lib