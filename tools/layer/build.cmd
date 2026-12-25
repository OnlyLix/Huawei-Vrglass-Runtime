@echo off
rem Build hwrx-layer.exe (OpenXR API Layer manager helper / launcher).
setlocal
call "%~dp0..\..\build_env.cmd"
if errorlevel 1 exit /b 1
cd /d "%~dp0"
cl /nologo /O2 /W3 /utf-8 /EHsc /Fe:hwrx-layer.exe ^
  hwrx-layer.cpp hwrx_layer.cpp advapi32.lib shell32.lib user32.lib kernel32.lib
if errorlevel 1 exit /b 1
echo build ok: hwrx-layer.exe