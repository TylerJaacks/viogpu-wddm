# Lists the modes the display driver reports and switches between some of
# them through ChangeDisplaySettingsEx (DrvGetModes, DrvEnablePDEV and the
# miniport's SET_CURRENT_MODE). The calls are made from C# so the device name
# really is NULL (PowerShell 2 turns $null into "" for string parameters).
$src = @"
using System;
using System.Text;
using System.Threading;
using System.Runtime.InteropServices;
public static class Disp {
  [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)]
  public struct DEVMODE {
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst=32)] public string dmDeviceName;
    public short dmSpecVersion, dmDriverVersion, dmSize, dmDriverExtra;
    public int dmFields, dmPositionX, dmPositionY, dmDisplayOrientation, dmDisplayFixedOutput;
    public short dmColor, dmDuplex, dmYResolution, dmTTOption, dmCollate;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst=32)] public string dmFormName;
    public short dmLogPixels;
    public int dmBitsPerPel, dmPelsWidth, dmPelsHeight, dmDisplayFlags, dmDisplayFrequency;
    public int dmICMMethod, dmICMIntent, dmMediaType, dmDitherType, dmReserved1, dmReserved2, dmPanningWidth, dmPanningHeight;
  }
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern bool EnumDisplaySettings(string dev, int mode, ref DEVMODE dm);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int ChangeDisplaySettingsEx(string dev, ref DEVMODE dm, IntPtr hwnd, int flags, IntPtr lParam);
  static DEVMODE New() { DEVMODE d = new DEVMODE(); d.dmSize = (short)Marshal.SizeOf(typeof(DEVMODE)); return d; }
  static string Cur() { DEVMODE d = New(); EnumDisplaySettings(null, -1, ref d); return d.dmPelsWidth + "x" + d.dmPelsHeight + "x" + d.dmBitsPerPel; }
  static int Set(int w, int h, int flags) { DEVMODE d = New(); EnumDisplaySettings(null, -1, ref d); d.dmPelsWidth = w; d.dmPelsHeight = h; d.dmFields = 0x180000; return ChangeDisplaySettingsEx(null, ref d, IntPtr.Zero, flags, IntPtr.Zero); }
  public static string Run() {
    StringBuilder sb = new StringBuilder();
    DEVMODE d = New(); int i = 0;
    sb.Append("modes: ");
    while (EnumDisplaySettings(null, i, ref d)) { sb.Append(d.dmPelsWidth + "x" + d.dmPelsHeight + "x" + d.dmBitsPerPel + "@" + d.dmDisplayFrequency + " "); i++; d = New(); }
    sb.AppendLine("(" + i + ")");
    sb.AppendLine("current: " + Cur());
    int[][] t = new int[][] { new int[] {1280, 800}, new int[] {800, 600}, new int[] {1024, 768} };
    foreach (int[] m in t) {
      int r = Set(m[0], m[1], m[0] == 1024 ? 1 : 0);
      Thread.Sleep(3000);
      sb.AppendLine("set " + m[0] + "x" + m[1] + ": result " + r + ", now " + Cur());
    }
    return sb.ToString();
  }
}
"@
Add-Type -TypeDefinition $src
[Disp]::Run()
