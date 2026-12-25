@echo off
rem Build hwrx-fusion.exe: dispatcher + pluggable backends + JSON profiles.
setlocal
call "%~dp0..\..\build_env.cmd"
if errorlevel 1 exit /b 1
cd /d "%~dp0"
if not exist obj mkdir obj
cl /nologo /O2 /W3 /std:c++17 /EHsc /utf-8 /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS ^
  /Fe:hwrx-fusion.exe /Fo:obj\ hwrx-fusion.cpp backend_cf20.cpp backend_xinput.cpp fusion_profile.cpp fusion_cache.cpp cf20_proto.c ^
  windowsapp.lib winmm.lib
if errorlevel 1 exit /b 1
echo build ok: hwrx-fusion.exe