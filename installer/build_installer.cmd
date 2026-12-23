@echo off
rem Build the single-file HWvrglass Runtime installer (wizard exe + embedded payload).
rem Usage: build_installer.cmd <runtime_dir> <output_exe>
rem   runtime_dir : populated package directory, e.g. D:\VRGLASS_Release\HWvrglass-Runtime-V1.0
rem   output_exe  : path of the installer exe to write
setlocal
if "%~1"=="" goto :usage
if "%~2"=="" goto :usage
set "RT=%~1"
set "OUT=%~2"
set "DIR=%~dp0"
set "CSC=%WINDIR%\Microsoft.NET\Framework64\v4.0.30319\csc.exe"
if not exist "%CSC%" set "CSC=%WINDIR%\Microsoft.NET\Framework\v4.0.30319\csc.exe"
if not exist "%CSC%" (
  echo [build] csc.exe not found
  exit /b 1
)
set "TMPZIP=%TEMP%\hwrx_payload_%RANDOM%.zip"
powershell -NoProfile -ExecutionPolicy Bypass -Command "if (Test-Path -LiteralPath '%RT%') { Add-Type -AssemblyName System.IO.Compression.FileSystem; [System.IO.Compression.ZipFile]::CreateFromDirectory('%RT%', '%TMPZIP%', [System.IO.Compression.CompressionLevel]::Optimal, $false) } else { exit 1 }"
if errorlevel 1 (
  echo [build] failed to pack payload from "%RT%"
  exit /b 1
)
"%CSC%" /nologo /codepage:65001 /target:winexe /platform:anycpu /optimize+ /win32manifest:"%DIR%app.manifest" ^
  /r:System.dll /r:System.Core.dll /r:System.Drawing.dll /r:System.Windows.Forms.dll ^
  /r:System.IO.Compression.dll /r:System.IO.Compression.FileSystem.dll ^
  /resource:"%TMPZIP%",HWvrglass.payload.zip ^
  /out:"%OUT%" "%DIR%Installer.cs"
set "RC=%ERRORLEVEL%"
del /q "%TMPZIP%" >nul 2>&1
if not "%RC%"=="0" exit /b %RC%
echo [build] ok: %OUT%
exit /b 0
:usage
echo Usage: build_installer.cmd ^<runtime_dir^> ^<output_exe^>
exit /b 2