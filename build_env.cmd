@echo off
rem Locate Visual Studio Build Tools and initialize the x64 MSVC environment.
rem Usage (from another batch file, already inside setlocal):
rem     call "%~dp0build_env.cmd"
set "LOCAL_VS=%~dp0..\..\VSBuildTools"
if exist "%LOCAL_VS%\VC\Auxiliary\Build\vcvars64.bat" (
    call "%LOCAL_VS%\VC\Auxiliary\Build\vcvars64.bat" >nul
    if errorlevel 1 exit /b 1
    echo [build_env] VS=%LOCAL_VS%
    exit /b 0
)
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo [build_env] vswhere.exe not found. Install Visual Studio Build Tools with the C++ workload.
    exit /b 1
)
set "VSINSTALL="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSINSTALL=%%i"
if not defined VSINSTALL (
    echo [build_env] No Visual Studio installation with MSVC x64 tools was found.
    exit /b 1
)
if not exist "%VSINSTALL%\VC\Auxiliary\Build\vcvars64.bat" (
    echo [build_env] vcvars64.bat not found under "%VSINSTALL%".
    exit /b 1
)
call "%VSINSTALL%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
echo [build_env] VS=%VSINSTALL%
exit /b 0