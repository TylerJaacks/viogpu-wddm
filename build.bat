@echo off
setlocal enabledelayedexpansion

rem Builds the viogpu drivers from viogpu.sln.
rem
rem Usage: build.bat [driver...] [arch...] [os...] [Debug^|Release] [/Build^|/Rebuild^|/Clean]
rem
rem   driver   viogpu3d, viogpudo, viogpu7, viogpuxp or all  (default: all)
rem   arch     x86, x64 or ARM64                    (default: host architecture)
rem   os       Win10, Win11 or Win7                 (default: Win10 Win11)
rem
rem MSBuild is taken from PATH when it is there (EWDK or a Developer Command
rem Prompt); otherwise the newest Visual Studio with MSBuild is located with
rem vswhere. The WDK must be installed for that Visual Studio.
rem
rem Win7 builds the Windows 7 drivers, each from its own solution:
rem viogpu7 (WDDM 1.1 with Aero, viogpu7\viogpu7.sln) and viogpuxp (XPDM,
rem viogpuxp\viogpuxp.sln). x64 only, and with a WDK no newer than
rem 10.0.19041 (Windows 10, version 2004). MSBuild comes from PATH (an EWDK
rem 2004 prompt) or else from Visual Studio 2019, located with vswhere.

set "ROOT=%~dp0"
set "DRIVERS="
set "ARCHS="
set "OSES="
set "FLAVOR=Release"
set "ACTION=Build"

:parse
if "%~1"=="" goto parsed
set "ARG=%~1"
if /I "%ARG%"=="viogpu3d" set "DRIVERS=!DRIVERS! viogpu3d" & goto next
if /I "%ARG%"=="viogpudo" set "DRIVERS=!DRIVERS! viogpudo" & goto next
if /I "%ARG%"=="viogpuxp" set "DRIVERS=!DRIVERS! viogpuxp" & goto next
if /I "%ARG%"=="viogpu7"  set "DRIVERS=!DRIVERS! viogpu7" & goto next
if /I "%ARG%"=="all"      set "DRIVERS=!DRIVERS! all" & goto next
if /I "%ARG%"=="x86"      set "ARCHS=!ARCHS! x86" & goto next
if /I "%ARG%"=="x64"      set "ARCHS=!ARCHS! x64" & goto next
if /I "%ARG%"=="amd64"    set "ARCHS=!ARCHS! x64" & goto next
if /I "%ARG%"=="ARM64"    set "ARCHS=!ARCHS! ARM64" & goto next
if /I "%ARG%"=="Win10"    set "OSES=!OSES! Win10" & goto next
if /I "%ARG%"=="Win11"    set "OSES=!OSES! Win11" & goto next
if /I "%ARG%"=="Win7"     set "OSES=!OSES! Win7" & goto next
if /I "%ARG%"=="Debug"    set "FLAVOR=Debug" & goto next
if /I "%ARG%"=="Release"  set "FLAVOR=Release" & goto next
if /I "%ARG%"=="/Build"   set "ACTION=Build" & goto next
if /I "%ARG%"=="/Rebuild" set "ACTION=Rebuild" & goto next
if /I "%ARG%"=="/Clean"   set "ACTION=Clean" & goto next
if /I "%ARG%"=="/?"       goto usage
if /I "%ARG%"=="-h"       goto usage
if /I "%ARG%"=="--help"   goto usage
echo error: unknown argument "%ARG%"
goto usage_error
:next
shift
goto parse

:parsed
if not defined DRIVERS set "DRIVERS=all"
rem viogpu7 and viogpuxp exist only as Win7 x64, so default to that when
rem only they are named.
set "WIN7ONLY=1"
for %%d in (!DRIVERS!) do if /I not "%%d"=="viogpuxp" if /I not "%%d"=="viogpu7" set "WIN7ONLY="
if defined WIN7ONLY (
  if not defined OSES set "OSES=Win7"
  if not defined ARCHS set "ARCHS=x64"
)

rem The machine architecture, from the registry: PROCESSOR_ARCHITECTURE describes
rem the calling process, and an x64 process on an ARM64 machine reports AMD64.
set "HOST_ARCH=%PROCESSOR_ARCHITECTURE%"
for /f "tokens=3" %%a in ('reg query "HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Environment" /v PROCESSOR_ARCHITECTURE 2^>nul') do set "HOST_ARCH=%%a"

rem The WDK's InfVerif and ApiValidator steps load x86-only binaries that fail
rem on ARM64 hosts after a successful compile and link, which aborts packaging.
set "EXTRA_PROPS="
if /I "%HOST_ARCH%"=="ARM64" set "EXTRA_PROPS=-p:SkipPackageVerification=true -p:ApiValidator_Enable=false"

if not defined ARCHS (
  if /I "!HOST_ARCH!"=="AMD64" set "ARCHS=x64"
  if /I "!HOST_ARCH!"=="ARM64" set "ARCHS=ARM64"
  if /I "!HOST_ARCH!"=="x86"   set "ARCHS=x86"
  if not defined ARCHS (
    echo error: cannot map host architecture "!HOST_ARCH!", pass x86, x64 or ARM64
    exit /b 1
  )
)

if not defined OSES set "OSES=Win10 Win11"

call :find_msbuild
if errorlevel 1 exit /b 1
echo Using "%MSBUILD%"

set "FAILED="
for %%o in (%OSES%) do (
  for %%a in (%ARCHS%) do (
    for %%d in (%DRIVERS%) do call :build %%d %%o %%a
  )
)

echo.
if defined FAILED (
  echo FAILED:!FAILED!
  exit /b 1
)
echo All targets succeeded.
exit /b 0

rem %1 driver, %2 OS, %3 platform
:build
if /I "%~2"=="Win7" goto build_win7
if /I "%~1"=="viogpuxp" (
  echo.
  echo ==== Skipping viogpuxp ^| %~2 ^| %~3, viogpuxp is a Windows 7 driver ^(pass Win7^) ====
  exit /b 0
)
if /I "%~1"=="viogpu7" (
  echo.
  echo ==== Skipping viogpu7 ^| %~2 ^| %~3, viogpu7 is a Windows 7 driver ^(pass Win7^) ====
  exit /b 0
)
if /I "%~2"=="Win11" if /I "%~3"=="x86" (
  echo.
  echo ==== Skipping %~1 ^| Win11 ^| x86, Windows 11 has no x86 version ====
  exit /b 0
)
set "TARGET=%~1"
if /I not "%ACTION%"=="Build" set "TARGET=%~1:%ACTION%"
if /I "%~1"=="all" set "TARGET=%ACTION%"
set "LOG=%ROOT%build_%~1_%~2_%~3_%FLAVOR%.log"
echo.
echo ==== %ACTION% %~1 ^| %~2 %FLAVOR% ^| %~3 ====
"%MSBUILD%" "%ROOT%viogpu.sln" -nologo -maxCpuCount -verbosity:minimal ^
  "-t:%TARGET%" "-p:Configuration=%~2 %FLAVOR%" "-p:Platform=%~3" %EXTRA_PROPS% ^
  "-flp:LogFile=%LOG%;Verbosity=normal"
if errorlevel 1 (
  set "FAILED=!FAILED! %~1/%~2/%~3"
  echo ==== FAILED, see !LOG! ====
)
exit /b 0

rem The Windows 7 drivers: each from its own solution, x64 only, and with a
rem WDK that still targets Windows 7, so a VS2019 MSBuild rather than the
rem newest one. "all" builds both.
:build_win7
if /I "%~1"=="all" (
  call :build_win7_one viogpu7 %~3 "%ROOT%viogpu7\viogpu7.sln"
  call :build_win7_one viogpuxp %~3 "%ROOT%viogpuxp\viogpuxp.sln"
  exit /b 0
)
if /I "%~1"=="viogpu7"  call :build_win7_one viogpu7 %~3 "%ROOT%viogpu7\viogpu7.sln" & exit /b 0
if /I "%~1"=="viogpuxp" call :build_win7_one viogpuxp %~3 "%ROOT%viogpuxp\viogpuxp.sln" & exit /b 0
echo.
echo ==== Skipping %~1 ^| Win7 ^| %~3, only viogpu7 and viogpuxp support Windows 7 ====
exit /b 0

rem %1 driver, %2 platform, %3 solution
:build_win7_one
if /I not "%~2"=="x64" (
  echo.
  echo ==== Skipping %~1 ^| Win7 ^| %~2, the Windows 7 drivers are built for x64 only ====
  exit /b 0
)
if not defined MSBUILD_WIN7 call :find_msbuild_win7
if not defined MSBUILD_WIN7 (
  set "FAILED=!FAILED! %~1/Win7/%~2"
  exit /b 0
)
set "LOG=%ROOT%build_%~1_Win7_%~2_%FLAVOR%.log"
echo.
echo ==== %ACTION% %~1 ^| Win7 %FLAVOR% ^| %~2 ====
echo Using "!MSBUILD_WIN7!"
"!MSBUILD_WIN7!" "%~3" -nologo -maxCpuCount -verbosity:minimal ^
  "-t:%ACTION%" "-p:Configuration=Win7 %FLAVOR%" "-p:Platform=x64" %EXTRA_PROPS% ^
  "-flp:LogFile=%LOG%;Verbosity=normal"
if errorlevel 1 (
  set "FAILED=!FAILED! %~1/Win7/%~2"
  echo ==== FAILED, see !LOG! ====
)
exit /b 0

:find_msbuild_win7
set "MSBUILD_WIN7="
for /f "delims=" %%i in ('where msbuild.exe 2^>nul') do if not defined MSBUILD_WIN7 set "MSBUILD_WIN7=%%i"
if defined MSBUILD_WIN7 exit /b 0
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
  for /f "usebackq delims=" %%i in (`"%VSWHERE%" -version [16.0^,17.0^) -products * -requires Microsoft.Component.MSBuild -find MSBuild\**\Bin\MSBuild.exe`) do (
    if not defined MSBUILD_WIN7 set "MSBUILD_WIN7=%%i"
  )
)
if defined MSBUILD_WIN7 exit /b 0
echo error: no MSBuild for the Windows 7 build. Run build.bat from an EWDK for
echo   Windows 10 version 2004 prompt, or install Visual Studio 2019 with the
echo   WDK for Windows 10 version 2004 (10.0.19041).
exit /b 1

:find_msbuild
set "MSBUILD="
for /f "delims=" %%i in ('where msbuild.exe 2^>nul') do if not defined MSBUILD set "MSBUILD=%%i"
if defined MSBUILD exit /b 0
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto no_vswhere
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.Component.MSBuild -find MSBuild\**\Bin\MSBuild.exe`) do (
  if not defined MSBUILD set "MSBUILD=%%i"
)
if defined MSBUILD exit /b 0
echo error: no Visual Studio installation with MSBuild was found
exit /b 1
:no_vswhere
echo error: msbuild.exe is not on PATH and vswhere.exe was not found at
echo   "%VSWHERE%"
echo Install Visual Studio 2022 with the WDK, or run from an EWDK or Developer Command Prompt.
exit /b 1

:usage
echo Usage: build.bat [driver...] [arch...] [os...] [Debug^|Release] [/Build^|/Rebuild^|/Clean]
echo.
echo   driver   viogpu3d, viogpudo, viogpu7, viogpuxp or all  (default: all)
echo   arch     x86, x64 or ARM64                    (default: host architecture)
echo   os       Win10, Win11 or Win7                 (default: Win10 Win11)
echo.
echo Win7 builds viogpu7 and viogpuxp, for x64, and needs the EWDK or WDK
echo for Windows 10 version 2004 (10.0.19041) with Visual Studio 2019.
echo.
echo Example: build.bat viogpu3d ARM64 Win11 Debug
echo          build.bat viogpu7
exit /b 0
:usage_error
echo Run "build.bat /?" for usage.
exit /b 1
