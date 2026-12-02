@echo off
rem enable-aero.cmd -- turns on Aero (desktop composition) with viogpu7.
rem
rem viogpu7 renders Direct3D in software. Windows 7 enables Aero only after
rem the Windows Experience Index (WinSAT) rates the graphics fast enough,
rem which software rendering in a virtual machine does not. CompositionPolicy
rem = 2 tells the Desktop Window Manager to compose without that rating.
rem
rem Run it as the user who wants Aero, from an elevated command prompt (it
rem restarts the Desktop Window Manager Session Manager service), then pick
rem an Aero theme in Control Panel, Personalization. Undo: enable-aero.cmd /undo

if /i "%~1"=="/undo" (
  reg delete "HKCU\Software\Microsoft\Windows\DWM" /v CompositionPolicy /f
) else (
  reg add "HKCU\Software\Microsoft\Windows\DWM" /v CompositionPolicy /t REG_DWORD /d 2 /f
)
if errorlevel 1 exit /b 1
net stop uxsms
net start uxsms
if errorlevel 1 (
  echo Could not restart the Desktop Window Manager service. Run this from an
  echo elevated command prompt, or log off and on again.
  exit /b 1
)
echo Done. Choose an Aero theme in Control Panel, Personalization.
