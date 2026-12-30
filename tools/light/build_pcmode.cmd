@echo off
rem Build the "back to PC mode" helper (calls the vendor Hmd.dll setPCMode).
setlocal
call "%~dp0..\..\build_env.cmd"
if errorlevel 1 exit /b 1
cd /d "%~dp0"
cl /nologo /O2 /MD /utf-8 /D_CRT_SECURE_NO_WARNINGS /Fe:hwrx-pcmode.exe hwrx-pcmode.c hid.lib