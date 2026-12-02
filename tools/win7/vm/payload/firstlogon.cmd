@echo off
rem First logon (once, from the unattended install): record the display state
rem before any driver, stage the package and register check.cmd to run at
rem every later logon.
set P=%1\viogpuxp-test
set L=%P%\logs\firstlogon.log
echo [%date% %time%] firstlogon > %L%
bcdedit /enum {current} >> %L% 2>&1
wmic path Win32_VideoController get Name,PNPDeviceID,Status,DriverVersion,CurrentHorizontalResolution,CurrentVerticalResolution /format:list >> %L% 2>&1
echo --- pnputil >> %L%
for %%i in (%P%\pkg\*.inf) do pnputil -a %%i >> %L% 2>&1
echo pnputil exit %errorlevel% >> %L%
wmic path Win32_VideoController get Name,PNPDeviceID,Status,ConfigManagerErrorCode,DriverVersion /format:list >> %L% 2>&1
rem Every later logon runs check.cmd
reg add HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Run /v viogpuxpcheck /t REG_SZ /d "cmd /c for %%d in (D E F G H I J K) do if exist %%d:\viogpuxp-test\check.cmd call %%d:\viogpuxp-test\check.cmd %%d:" /f >> %L% 2>&1
echo [%date% %time%] rebooting >> %L%
shutdown -r -t 10
