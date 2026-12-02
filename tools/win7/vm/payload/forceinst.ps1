# Installs the driver package on the virtio GPU even though, with no catalog, it ranks
# below the inbox VGA driver (what Device Manager's "Have Disk" does).
param([string]$Inf)
$src = @"
using System;
using System.Runtime.InteropServices;
public static class NewDev {
  [DllImport("newdev.dll", CharSet=CharSet.Unicode, SetLastError=true)]
  public static extern bool UpdateDriverForPlugAndPlayDevices(IntPtr hwnd, string hwid, string inf, uint flags, out bool reboot);
}
"@
Add-Type -TypeDefinition $src
$reboot = $false
$ok = [NewDev]::UpdateDriverForPlugAndPlayDevices([IntPtr]::Zero, "PCI\VEN_1AF4&DEV_1050&SUBSYS_11001AF4&REV_01", $Inf, 1, [ref]$reboot)
$err = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
"UpdateDriverForPlugAndPlayDevices: ok=$ok lastError=$err reboot=$reboot"
