@echo off
rem Build posehost and all standalone tools from this source tree.
rem Monado itself is built separately with CMake; see README.txt.
setlocal
set ROOT=%~dp0
call "%ROOT%tools\panel\build.cmd" || goto :fail
call "%ROOT%tools\overlay\build.cmd" || goto :fail
call "%ROOT%tools\3dof\build_3dof.cmd" || goto :fail
call "%ROOT%tools\fusion\build.cmd" || goto :fail
call "%ROOT%tools\desktop\build_desktop.cmd" || goto :fail
call "%ROOT%tools\switch\build.cmd" || goto :fail
call "%ROOT%tools\selfcheck\build.cmd" || goto :fail
call "%ROOT%tools\watch\build.cmd" || goto :fail
call "%ROOT%tools\light\build_light.cmd" || goto :fail
call "%ROOT%tools\light\build_pcmode.cmd" || goto :fail
call "%ROOT%fakehost\build_posehost.cmd" || goto :fail
call "%ROOT%launcher\build.cmd" || goto :fail
echo.
echo All tools built successfully.
exit /b 0
:fail
echo.
echo Build failed.
exit /b 1