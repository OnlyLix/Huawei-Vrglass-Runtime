@echo off
rem Build and run the offline fusion tests (decoder + profile; no BLE hardware).
setlocal
call "%~dp0..\..\build_env.cmd"
if errorlevel 1 exit /b 1
cd /d "%~dp0"
if not exist obj\test mkdir obj\test
cl /nologo /O2 /W3 /D_CRT_SECURE_NO_WARNINGS /Fe:hwrx-fusion-test.exe /Fo:obj\test\ ^
  test_proto.c cf20_proto.c
if errorlevel 1 exit /b 1
hwrx-fusion-test.exe
if errorlevel 1 exit /b 1
cl /nologo /O2 /W3 /std:c++17 /EHsc /utf-8 /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS ^
  /Fe:hwrx-fusion-profile-test.exe /Fo:obj\test\ test_profile.cpp fusion_profile.cpp ^
  windowsapp.lib
if errorlevel 1 exit /b 1
hwrx-fusion-profile-test.exe
if errorlevel 1 exit /b 1
cl /nologo /O2 /W3 /std:c++17 /EHsc /D_CRT_SECURE_NO_WARNINGS ^
  /Fe:hwrx-fusion-cache-test.exe /Fo:obj\test\ test_cache.cpp fusion_cache.cpp
if errorlevel 1 exit /b 1
hwrx-fusion-cache-test.exe
if errorlevel 1 exit /b 1