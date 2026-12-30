@echo off
rem Build hwrx-overlay.exe (desktop | menu | calib).
setlocal
call "%~dp0..\..\build_env.cmd"
if errorlevel 1 exit /b 1
cd /d "%~dp0"
if not exist obj mkdir obj
lib /nologo /def:"..\..\third_party\openxr_loader\openxr_loader.def" /machine:x64 /out:obj\openxr_loader.lib
if errorlevel 1 exit /b 1
cl /nologo /O2 /W3 /std:c++17 /EHsc /utf-8 /DUNICODE /D_UNICODE /Fe:hwrx-overlay.exe /Fo:obj\ ^
  /I "..\..\monado\src\external\openxr_includes" ^
  main.cpp ov_common.cpp ov_xr.cpp ov_desktop.cpp ov_menu.cpp ov_perf.cpp ov_gun.cpp ov_calib.cpp ov_hud.cpp ^
  ..\..\monado\src\xrt\compositor\main\hwrx_settings.c ^
  obj\openxr_loader.lib ^
  d3d11.lib dxgi.lib d2d1.lib dwrite.lib d3dcompiler.lib winmm.lib user32.lib gdi32.lib ole32.lib pdh.lib shell32.lib comdlg32.lib uuid.lib
if errorlevel 1 exit /b 1
echo build ok: hwrx-overlay.exe