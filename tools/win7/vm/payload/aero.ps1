# Turns on Desktop Window Manager composition (Aero) for the logged-on user
# and records whether it took: the DWM policy, the adapter's reported memory,
# DWM's own events, and the composition state after each step.
# PowerShell 2.0 compatible; writes logs\aero.log.
$L = (Split-Path $MyInvocation.MyCommand.Path) + "\logs\aero.log"
function Log($s) { Add-Content -Path $L -Value $s -Encoding ascii }
Log ("[{0}] aero probe" -f (Get-Date))
Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices;
public static class Dwm {
  [DllImport("dwmapi.dll")] public static extern int DwmIsCompositionEnabled(out bool enabled);
  [DllImport("dwmapi.dll")] public static extern int DwmEnableComposition(uint action);
  [DllImport("dwmapi.dll")] public static extern int DwmGetColorizationColor(out uint color, out bool opaque);
  [DllImport("uxtheme.dll", CharSet=CharSet.Unicode)] public static extern int GetCurrentThemeName(System.Text.StringBuilder f, int fl, System.Text.StringBuilder c, int cl, System.Text.StringBuilder s, int sl);
  [DllImport("uxtheme.dll")] public static extern bool IsThemeActive();
}
"@
function Probe($tag) {
  $e = $false; $hr = [Dwm]::DwmIsCompositionEnabled([ref]$e)
  $c = [uint32]0; $o = $false; $hr2 = [Dwm]::DwmGetColorizationColor([ref]$c, [ref]$o)
  $f = New-Object System.Text.StringBuilder 260; $cn = New-Object System.Text.StringBuilder 260; $sz = New-Object System.Text.StringBuilder 260
  [void][Dwm]::GetCurrentThemeName($f, 260, $cn, 260, $sz, 260)
  Log ("{0}: DwmIsCompositionEnabled hr=0x{1:X8} enabled={2} colorization hr=0x{3:X8} color=0x{4:X8} opaque={5} style={6} color={7} themeActive={8}" -f $tag, $hr, $e, $hr2, $c, $o, $f, $cn, [Dwm]::IsThemeActive())
}
Log (sc.exe query uxsms | Out-String)
Log (reg.exe query "HKCU\Software\Microsoft\Windows\DWM" | Out-String)
Log (reg.exe query "HKLM\Software\Microsoft\Windows\DWM" | Out-String)
Log (reg.exe query "HKLM\SYSTEM\CurrentControlSet\Control\Video" /s /v HardwareInformation.MemorySize | Out-String)
Log (wevtutil qe Application "/q:*[System[Provider[@Name='Desktop Window Manager']]]" /c:10 /rd:true /f:text | Out-String)
Probe "before"
# Software rendering in an emulated guest cannot pass WinSAT's DWM
# benchmark; CompositionPolicy=2 tells DWM to compose without it.
Log (reg.exe add "HKCU\Software\Microsoft\Windows\DWM" /v CompositionPolicy /t REG_DWORD /d 2 /f | Out-String)
Log (cmd /c "net stop uxsms 2>&1" | Out-String)
Log (cmd /c "net start uxsms 2>&1" | Out-String)
Start-Sleep 20; Probe "after policy 2"
$hr = [Dwm]::DwmEnableComposition(1); Log ("DwmEnableComposition(ENABLE) hr=0x{0:X8}" -f $hr)
Start-Sleep 3; Probe "after enable"
Log "--- applying aero.theme"
Log (cmd /c "net stop themes 2>&1 & net start themes 2>&1" | Out-String)
Start-Sleep 20
# Opening a .theme file applies it (and leaves the Personalization window open).
Start-Process "C:\Windows\Resources\Themes\aero.theme"
Start-Sleep 60; Probe "after theme"
Log (reg.exe query "HKCU\Software\Microsoft\Windows\CurrentVersion\Themes" /v CurrentTheme | Out-String)
Start-Sleep 30; Probe "after 30s more"
Probe "end"
Log "done"
