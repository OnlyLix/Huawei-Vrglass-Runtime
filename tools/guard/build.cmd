@echo off
setlocal
set CSC=%SystemRoot%\Microsoft.NET\Framework64\v4.0.30319\csc.exe
if not exist "%CSC%" set CSC=%SystemRoot%\Microsoft.NET\Framework\v4.0.30319\csc.exe
pushd "%~dp0"
"%CSC%" /nologo /optimize+ /target:winexe /out:hwrx-guard.exe /r:System.dll hwrx-guard.cs
if errorlevel 1 (
  echo hwrx-guard build FAILED
  popd
  exit /b 1
)
echo hwrx-guard.exe built
popd
endlocal