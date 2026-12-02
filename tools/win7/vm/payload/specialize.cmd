@echo off
rem Runs as SYSTEM in the specialize pass. %1 is the payload drive.
set P=%1\viogpuxp-test
echo [%date% %time%] specialize > %P%\logs\specialize.log
bcdedit /set testsigning on >> %P%\logs\specialize.log 2>&1
certutil -addstore Root %P%\VirtIOTestCert.cer >> %P%\logs\specialize.log 2>&1
certutil -f -addstore TrustedPublisher %P%\VirtIOTestCert.cer >> %P%\logs\specialize.log 2>&1
reg add HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System /v EnableLUA /t REG_DWORD /d 0 /f >> %P%\logs\specialize.log 2>&1
rem Show driver DbgPrint output in an attached debugger or DebugView
reg add "HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Debug Print Filter" /v IHVVIDEO /t REG_DWORD /d 0xF /f >> %P%\logs\specialize.log 2>&1
reg add "HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Debug Print Filter" /v DEFAULT /t REG_DWORD /d 0xF /f >> %P%\logs\specialize.log 2>&1
echo done >> %P%\logs\specialize.log
