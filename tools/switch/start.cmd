@echo off
rem Put the "OpenXR" row inside the official HwPCVR Assistant's left nav,
rem right under "设置", drawn the way the native menu items are.
rem
rem Nothing here modifies the assistant: hwrx-switch.exe only creates its own
rem frameless top-most row and keeps it glued to the assistant client area.
rem It is built /SUBSYSTEM:WINDOWS, so this script never leaves a console behind.
rem
rem Knobs:
rem   --anchor sidebar   dock into the nav column (topbar = old strip)
rem   --btn-x/y/w/h N    sidebar row geometry in DIP (16 / 397 / 193 / 34)
rem   --bg / --fg / --hot  colours, taken from the assistant itself
rem                        (bg 090908 = nav column, fg E6E7EA = label,
rem                         hot 141A2E = hover, same family as the selected row)
rem   --no-handover      button only logs, does not switch the runtime
rem   --debug            translucent, easier to see while tuning
setlocal
start "" "%~dp0hwrx-switch.exe" --target HwPCVRAssistant.exe ^
  --anchor sidebar --btn-x 16 --btn-y 397 --btn-w 193 --btn-h 34 ^
  --bg 090908 --fg E6E7EA --hot 141A2E
