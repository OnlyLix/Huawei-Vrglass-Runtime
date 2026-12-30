@echo off
rem Build the HUAWEI XR control centre. One exe, no runtime to install.
setlocal
call "%~dp0..\..\build_env.cmd"
if errorlevel 1 exit /b 1
cd /d "%~dp0"
cl /nologo /O2 /W3 /utf-8 /EHsc /DUNICODE /D_UNICODE /Fe:hwrx-panel.exe /Tp panel.c ..\layer\hwrx_layer.cpp ^
  d2d1.lib dwrite.lib setupapi.lib hid.lib ole32.lib user32.lib gdi32.lib advapi32.lib shell32.lib comdlg32.lib uuid.lib