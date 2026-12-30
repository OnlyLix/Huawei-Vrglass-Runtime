@echo off
setlocal
chcp 65001 >nul
set "ROOT=%~dp0"
set "PS1=%ROOT%tools\hwrx-feedback.ps1"
if not exist "%PS1%" (
  echo [hwrx] missing tools\hwrx-feedback.ps1
  if /i not "%~1"=="--no-pause" pause
  exit /b 1
)
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%PS1%"
set "RC=%ERRORLEVEL%"
if /i not "%~1"=="--no-pause" (
  echo.
  pause
)
exit /b %RC%
