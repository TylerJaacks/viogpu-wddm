@echo off
rem Runs at every logon after firstlogon.cmd. The first time, it force-installs
rem the driver and reboots; after that it records the display state, exercises
rem mode changes, runs d3d9test.exe and the Aero probe (aero.ps1), and powers
rem off so the host can read the logs (unless hold.txt asks it to stay up).
set P=%1\viogpuxp-test
if not exist %P%\logs\firstlogon.log exit /b 0
if exist %P%\logs\forceinst.log goto check
set L=%P%\logs\forceinst.log
echo [%date% %time%] forceinst > %L%
rem replace.on: the driver is already installed, swap its files in place
rem (no setup prompt). A loaded image cannot be overwritten, but it can be
rem renamed out of the way.
if not exist %P%\replace.on goto install
for %%f in (%P%\pkg\*.sys) do (
  del /f %windir%\system32\drivers\%%~nf.old >> %L% 2>&1
  ren %windir%\system32\drivers\%%~nxf %%~nf.old >> %L% 2>&1
  copy /y %%f %windir%\system32\drivers\ >> %L% 2>&1
)
rem 64-bit DLLs go to System32, the 32-bit UMD (*32.dll) to SysWOW64
for %%f in (%P%\pkg\*.dll) do (
  if /i "%%~nf"=="viogpu7um32" (
    del /f %windir%\SysWOW64\%%~nf.old >> %L% 2>&1
    ren %windir%\SysWOW64\%%~nxf %%~nf.old >> %L% 2>&1
    copy /y %%f %windir%\SysWOW64\ >> %L% 2>&1
  ) else (
    del /f %windir%\system32\%%~nf.old >> %L% 2>&1
    ren %windir%\system32\%%~nxf %%~nf.old >> %L% 2>&1
    copy /y %%f %windir%\system32\ >> %L% 2>&1
  )
)
rem what the INF would write for the 32-bit UMD
if exist %P%\pkg\viogpu7um32.dll reg add "HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}\0000" /v UserModeDriverNameWow /t REG_MULTI_SZ /d viogpu7um32.dll /f >> %L% 2>&1
rem the hardware cursor (HWCursor) the INF now turns on
reg add "HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}\0000" /v HWCursor /t REG_DWORD /d 1 /f >> %L% 2>&1
echo replaced; rebooting >> %L%
shutdown -r -t 5
exit /b 0
:install
wmic recoveros set AutoReboot = False >> %L% 2>&1
wmic recoveros set DebugInfoType = 3 >> %L% 2>&1
for %%i in (%P%\pkg\*.inf) do set INF=%%i
echo installing %INF% >> %L%
powershell -ExecutionPolicy Bypass -NoProfile -File %P%\forceinst.ps1 -Inf %INF% >> %L% 2>&1
wmic path Win32_VideoController get Name,Status,ConfigManagerErrorCode,DriverVersion,InstalledDisplayDrivers /format:list >> %L% 2>&1
wevtutil qe Microsoft-Windows-CodeIntegrity/Operational /c:20 /rd:true /f:text > %P%\logs\ci0.log 2>&1
rem Forget display configurations saved under earlier drivers (pixel formats change)
reg delete HKLM\SYSTEM\CurrentControlSet\Control\GraphicsDrivers\Configuration /f >> %L% 2>&1
reg delete HKLM\SYSTEM\CurrentControlSet\Control\GraphicsDrivers\Connectivity /f >> %L% 2>&1
echo [%date% %time%] rebooting >> %L%
shutdown -r -t 10
exit /b 0
:check
set /a N=0
:n
set /a N+=1
if exist %P%\logs\check%N%.log goto n
set L=%P%\logs\check%N%.log
echo [%date% %time%] check %N% > %L%
wmic path Win32_VideoController get Name,PNPDeviceID,Status,ConfigManagerErrorCode,DriverVersion,InstalledDisplayDrivers,CurrentHorizontalResolution,CurrentVerticalResolution,CurrentBitsPerPixel /format:list >> %L% 2>&1
sc query viogpu7 >> %L% 2>&1
sc query viogpuxp >> %L% 2>&1
driverquery /v | findstr /i "viogpu vga" >> %L% 2>&1
reg query HKLM\SYSTEM\CurrentControlSet\Control\Video /s /v InstalledDisplayDrivers >> %L% 2>&1
copy /y %windir%\inf\setupapi.dev.log %P%\logs\setupapi.dev.log >nul 2>&1
wevtutil qe Microsoft-Windows-CodeIntegrity/Operational /c:20 /rd:true /f:text > %P%\logs\ci%N%.log 2>&1
wevtutil qe System /q:"*[System[(Level=1 or Level=2 or Level=3)]]" /c:30 /rd:true /f:text >> %P%\logs\events%N%.log 2>&1
echo --- modes / mode set >> %L%
powershell -ExecutionPolicy Bypass -NoProfile -File %P%\modes.ps1 >> %L% 2>&1
rem the 32-bit runtime DLLs, for reading crash addresses on the host
if not exist %P%\logs\wow64 mkdir %P%\logs\wow64
for %%d in (d3d9 ddraw d3d8 d3dim700 d3dim) do if exist %windir%\SysWOW64\%%d.dll copy /y %windir%\SysWOW64\%%d.dll %P%\logs\wow64\ >> %L% 2>&1
rem a crashing test must not stop the run behind a "stopped working" dialog
reg add "HKLM\SOFTWARE\Microsoft\Windows\Windows Error Reporting" /v DontShowUI /t REG_DWORD /d 1 /f >> %L% 2>&1
echo --- d3d9test >> %L%
if exist %P%\d3d9test.exe %P%\d3d9test.exe
if exist %P%\d3d9test32.exe %P%\d3d9test32.exe
echo --- virgltest >> %L%
if exist %P%\virgltest.exe %P%\virgltest.exe
echo --- ddtest >> %L%
if exist %P%\ddtest.exe %P%\ddtest.exe
echo --- dxvatest >> %L%
if exist %P%\dxvatest.exe %P%\dxvatest.exe
echo --- aero >> %L%
powershell -ExecutionPolicy Bypass -NoProfile -File %P%\aero.ps1 >> %L% 2>&1
rem window states while the host drives the Aero features (features.sh)
if exist %P%\winprobe.exe start "" %P%\winprobe.exe
if exist %P%\hold.txt (echo hold set, not powering off >> %L% & exit /b 0)
echo [%date% %time%] powering off in 90s >> %L%
shutdown -s -t 90
