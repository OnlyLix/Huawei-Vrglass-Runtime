@echo off
rem Offline tests for the OpenXR API Layer manager core.
setlocal
call "%~dp0..\..\build_env.cmd"
if errorlevel 1 exit /b 1
cd /d "%~dp0"
cl /nologo /O2 /W3 /utf-8 /EHsc /Fe:test_layer.exe ^
  test_layer.cpp hwrx_layer.cpp advapi32.lib shell32.lib user32.lib kernel32.lib
if errorlevel 1 exit /b 1
test_layer.exe