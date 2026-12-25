@echo off
rem Build the 3DoF publisher/probe. No CMake, no runtime.
setlocal
call "%~dp0..\..\build_env.cmd"
if errorlevel 1 exit /b 1
cd /d "%~dp0"
cl /nologo /O2 /MD /D_CRT_SECURE_NO_WARNINGS /I "..\..\monado\src\xrt\auxiliary" ^
  /Fe:hwrx-3dof.exe hwrx-3dof.c hwrx_ahrs.c ^
  setupapi.lib hid.lib winmm.lib