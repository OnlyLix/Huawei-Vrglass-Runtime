@echo off
rem Build posehost (fake SteamVR host): host.cpp + shm/haptic/guard/cam modules.
setlocal
call "%~dp0..\build_env.cmd"
if errorlevel 1 exit /b 1
cd /d "%~dp0"
cl /nologo /O2 /MT /EHsc /std:c++17 /wd4819 /I "..\monado\src\xrt\drivers\huawei" ^
  host.cpp host_shm.cpp host_haptic.cpp host_guard.cpp host_cam.cpp host_camtap.cpp ^
  /Fe:posehost_new.exe /link ole32.lib user32.lib shell32.lib winmm.lib
if errorlevel 1 exit /b 1
move /Y posehost_new.exe posehost.exe >nul
echo build ok: posehost.exe