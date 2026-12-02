# WDDM driver for viogpu

Windows guest drivers for the VirtIO GPU (`PCI\VEN_1AF4&DEV_1050`), derived
from [virtio-win/kvm-guest-drivers-windows](https://github.com/virtio-win/kvm-guest-drivers-windows).
The repository has four kernel-mode drivers for the same device. Install
one of them:

- **`viogpudo`** is a WDDM *display-only* driver. It handles modesetting and
  scanout, with no 3D acceleration. It builds with nothing but Visual Studio
  and the WDK.
- **`viogpu3d`** is a full WDDM driver with 3D acceleration. Its INF registers
  the **Neptune** user-mode driver (`neptune_umd.dll`, Mesa's Direct3D over
  virtio) as the Direct3D UMD, and the Venus Vulkan ICD (`virtio_icd.json` →
  `vulkan_virtio.dll`) as the Vulkan driver. Both user-mode pieces are built
  from a Mesa fork and packaged with the kernel driver.
- **`viogpu7`** is the **Windows 7** driver: WDDM 1.1, with a software
  Direct3D 9 user-mode driver (`viogpu7um.dll`) that is enough for **Aero**
  (glass, Flip 3D, live thumbnails, Peek, Snap). See [Windows 7](#windows-7).
- **`viogpuxp`** is the fallback **Windows 7** driver: an XPDM (VideoPort)
  miniport plus a GDI display driver, with modesetting and scanout only and
  the Basic theme.

Windows 7 can load neither `viogpudo` nor `viogpu3d`.

The two WDDM packages also ship `vgpusrv.exe` (`viogpusc`) and `viogpuap.exe`
(`viogpuap`). These are a user-mode service and agent that apply resolution
changes inside the interactive session.

| Path | Contents |
| --- | --- |
| `viogpudo\`, `viogpu3d\` | the two WDDM kernel-mode drivers (Windows 10/11) |
| `viogpu7\` | the WDDM 1.1 driver for Windows 7, with its own solution; `umd\` is the Direct3D 9 user-mode driver |
| `viogpuxp\` | the XPDM driver for Windows 7, with its own solution |
| `common\`, `shared\` | code shared by the drivers and the user-mode helpers |
| `viogpuap\`, `viogpusc\` | resolution agent and service |
| `VirtIO\` | VirtioLib, the virtio transport library the drivers link |
| `build\` | MSBuild props/targets, version resources, and the test certificate |
| `tools\win7\` | the Windows 7 test kit: a clang cross-build and a scripted QEMU VM |

## Prerequisites

- **Visual Studio 2022** with the *Desktop development with C++* workload,
  including the build tools for each architecture you target (**x86**,
  **x64**, **ARM64**).
- The **Windows Driver Kit (WDK)** for that Visual Studio. Alternatively, use an
  **EWDK** command prompt, which provides both.

A complete `viogpu3d` package additionally needs the Mesa user-mode drivers.
See [Building viogpu3d](#building-viogpu3d).

## Building

`build.bat` at the repository root builds `viogpu.sln`. If `msbuild.exe` is on
`PATH` (an EWDK or Developer Command Prompt), it uses that MSBuild. Otherwise it
locates the newest Visual Studio installation with `vswhere`, so a plain
`cmd` prompt works.

```
build.bat [driver...] [arch...] [os...] [Debug|Release] [/Build|/Rebuild|/Clean]

  driver   viogpu3d, viogpudo, viogpu7, viogpuxp or all  (default: all)
  arch     x86, x64 or ARM64                    (default: host architecture)
  os       Win10, Win11 or Win7                 (default: Win10 Win11)
```

`Win7` builds `viogpu7` and `viogpuxp` and nothing else, and those two build
only for `Win7` and `x64`, which are the defaults when only they are named.
They need an older WDK than the rest; see [Windows 7](#windows-7).

For example, `build.bat viogpudo x64 Win11` or
`build.bat viogpu3d ARM64 Win10 Debug /Rebuild`. Building one driver also
builds what it depends on: VirtioLib and the two user-mode helpers. Each
configuration writes a full log, `build_<driver>_<os>_<arch>_<flavor>.log`,
next to `build.bat`.

The installable package goes to `Install\<os>\<arch>\`. A Debug build goes to
`Install_Debug\<os>\<arch>\` instead. `<arch>` is `x86`, `amd64` or `ARM64`.
Windows 11 has no x86 version, so x86 is built for Win10 only, and
`build.bat` skips any Win11 x86 combination.

On an ARM64 build host, `build.bat` turns off the WDK's InfVerif and
ApiValidator steps. The WDK runs x86-only binaries for both, and on ARM64 they
fail after a successful compile and link, which stops the package from being
assembled.

## Building viogpudo

```
build.bat viogpudo
```

No other setup is needed. The package contains `viogpudo.sys`,
`viogpudo.inf`, `viogpudo.cat`, `vgpusrv.exe` and `viogpuap.exe`.

## Building viogpu3d

A `viogpu3d` package has two halves: the kernel driver and helpers from this
repository, and the user-mode drivers from the
[Mesa fork](https://github.com/utmapp/mesa). This section describes this
repository's half, and how it packages the other.

### The kernel driver alone

```
build.bat viogpu3d
```

Without the user-mode drivers this compiles and links `viogpu3d.sys`,
`vgpusrv.exe` and `viogpuap.exe`, warns that `VIOGPU_UMD_DIR` is not set, and
stops there. No package is assembled, because the INF would list files that
are not there. This is also what a build from Visual Studio does when the
variable is not set, so the driver can be compiled and debugged without the
Mesa half.

### With the user-mode drivers

Set `VIOGPU_UMD_DIR`, as an environment variable or an MSBuild property, to a
flat directory that holds the user-mode files under their final names:

| File | |
| --- | --- |
| `neptune_umd.dll` | required: the Direct3D user-mode driver |
| `vulkan_virtio.dll` | required: the Venus Vulkan ICD |
| `virtio_icd.json` | required: the ICD manifest, with `"library_path": ".\\vulkan_virtio.dll"` |
| `neptune_umd_arm64.dll`, `neptune_umd_ec.dll` | optional pair: the two views behind an ARM64X `neptune_umd.dll` |
| `vulkan_virtio_arm64.dll`, `vulkan_virtio_ec.dll` | optional pair: the two views behind an ARM64X `vulkan_virtio.dll` |
| `neptune_umd_x86.dll` | optional: the 32-bit Direct3D driver for WOW64 applications |

```
set VIOGPU_UMD_DIR=C:\path\to\umd
build.bat viogpu3d ARM64
```

The build packages the required files, and every optional set that is present,
next to `viogpu3d.sys` in `Install\<os>\<arch>\`, and generates an INF to
match: an optional set adds its `SourceDisksFiles` and `CopyFiles` entries, and
the 32-bit driver also adds the `UserModeDriverNameWow` registry value. The INF
is regenerated on every build, so it always describes the directory it was
built against. A required file that is missing, half of a pair, or a file that
does not apply to the target (ARM64X files outside an ARM64 build, the WOW64
driver in a 32-bit build) fails the build.

What the optional files are for:

- **ARM64X.** Windows on ARM runs native ARM64 processes and, under emulation,
  x64 ones, and no single DLL serves both. Each user-mode driver is therefore
  built for arm64 and for arm64ec, and the pair ships behind an ARM64X front
  DLL that keeps the plain name. The INF needs no other change: the adapter
  still registers `neptune_umd.dll` and `virtio_icd.json`. Without the pair,
  only native ARM64 applications can use the device.
- **WOW64.** 32-bit applications run as WOW64 processes on both x64 and ARM64
  Windows and can only load a 32-bit DLL; ARM64X has no 32-bit view. The
  32-bit driver has its own file name because dirid 13 (the DriverStore) has no
  WoW64 file-system redirection, so both drivers land in one directory, and it
  forbids renaming in `CopyFiles`. Without it, 32-bit applications fall back to
  WARP or fail to create a device.

The INF registers no Direct3D 9 UMD. The D3D9 slot of `UserModeDriverName`
is the token `<>`. dxgkrnl reports that token as "no driver", so the D3D9
runtime serves Direct3D 9 through `D3D9On12` on top of the D3D12 UMD. Any
other value in that slot either fails device creation or hides the adapter
entirely. That includes a UMD without `OpenAdapter`, `d3d9on12.dll` itself,
and an empty string.

### The driver version

Windows requires the Direct3D UMD's file version to equal the INF `DriverVer`
(`Device.Graphics.AdapterBase.DriverVersion`). The kernel driver stamps
`$(_NT_TARGET_MAJ).$(_RHEL_RELEASE_VERSION_).$(_BUILD_MAJOR_VERSION_).$(_BUILD_MINOR_VERSION_)`,
set in `build\Driver.RHEL.props`. That file is the one place the version is
defined: build the UMD with the same number.

### Revision stamps

A package names the commits it was built from. The INF header lists them:

```
; Built from:
;   viogpu-wddm     9ee33e8d9b
;   mesa            3eac9d327e
```

and the product version string of `viogpu3d.sys` carries the driver's own, as
in `100.6.101.58000 (git-9ee33e8d9b)`. A trailing `+` marks a build from a
tree with uncommitted changes. The values come from two optional environment
variables or MSBuild properties:

| Variable | |
| --- | --- |
| `VIOGPU_KMD_REVISION` | this repository; when unset, the build asks `git` |
| `VIOGPU_UMD_REVISION` | the Mesa fork the files in `VIOGPU_UMD_DIR` came from |

Whatever is neither set nor found is stamped `unknown`; nothing fails for lack
of a stamp.

## Signing

The build does not produce an installable signature. The WDK test-signs the
`.sys` with a certificate it generates for the local user, and leaves the
catalog unsigned. To sign a package for a test machine, sign the `.sys` and
the `.cat` with the repository's test certificate:

```
signtool sign /fd SHA256 /f build\VirtIOTestCert.pfx Install\<os>\<arch>\<driver>.sys
signtool sign /fd SHA256 /f build\VirtIOTestCert.pfx Install\<os>\<arch>\<driver>.cat
```

## Installing

On the guest, enable test signing (`bcdedit /set testsigning on`, then
reboot). Copy `build\VirtIOTestCert.cer` to the guest and trust it in **both**
the machine `Root` and `TrustedPublisher` stores:

```
certutil -addstore Root VirtIOTestCert.cer
certutil -addstore TrustedPublisher VirtIOTestCert.cer
```

Then install the whole package directory, for example:

```
pnputil /add-driver viogpu3d.inf /install
```

The kernel driver loads without a reboot. A healthy `viogpu3d` install shows
the *Red Hat VirtIO GPU 3D controller* device as *Started*, and Direct3D device
creation succeeds on the `0x1af4` adapter.

## Windows 7

### Which driver

Windows 7 has WDDM 1.1. `viogpudo` is a WDDM 1.2 display-only driver
(`DxgkInitializeDisplayOnlyDriver`), a model that first shipped in Windows 8,
and `viogpu3d` is WDDM 2.2 with user-mode drivers that need Direct3D 12-era
runtimes, so neither loads. WDDM 1.1 has no display-only model: a driver
must also provide a Direct3D 9 user-mode driver. Hence two Windows 7 drivers:

| | `viogpu7` | `viogpuxp` |
| --- | --- | --- |
| Model | WDDM 1.1 | XPDM (VideoPort) |
| Aero | yes, with `enable-aero.cmd` | no, Basic theme only |
| Direct3D 9 | yes, rendered in software, 64-bit applications only | no |
| Resolution | chosen in *Screen Resolution*; no automatic resizing | the same |
| Cost | the CPU renders the composited desktop | lowest |

Install one. Both match the same device. With both in the driver store,
Windows picks `viogpu7` (its INF has the better `FeatureScore`, `F8` against
`F9`, and the newer `DriverVer`); pick the other with *Have Disk...* in
Device Manager.

### viogpu7

- **`viogpu7.sys`**: a WDDM 1.1 kernel-mode driver. The VirtIO GPU is a 2D
  device, so the "GPU" is a worker in the driver that runs submitted work on
  the CPU: it keeps surfaces in guest RAM (a contiguous segment of up to
  128 MB, plus a 256 MB aperture over system memory) and copies finished
  frames to the host with `TRANSFER_TO_HOST_2D` and `RESOURCE_FLUSH`.
- **`viogpu7um.dll`**: a Direct3D 9 user-mode driver that renders in
  software: vertex and pixel shaders up to model 3.0, rasterization,
  texturing, depth/stencil and blending, all on the CPU. It is written for
  the Desktop Window Manager, which runs Direct3D 10.1 at feature level 9_3
  on top of Direct3D 9.

Aero works: glass with blur, window shadows and animations, Flip 3D
(Win+Tab), Alt+Tab and taskbar live thumbnails, Aero Peek and Aero Snap. In
an emulated x86_64 VM the desktop composes at about 8 frames per second.
Give the VM at least 2 GB of RAM.

What it does not do:

- **No Direct3D 10/11 hardware levels.** Direct3D 10.1 works at feature
  levels 9_x only.
- **One display.**
- **No automatic resizing**, as for `viogpuxp` (below).

Design notes, the Windows 7 requirements the driver has to meet (several are
undocumented), and debugging: [viogpu7/README.md](viogpu7/README.md).

### viogpuxp

- **`viogpuxp.sys`**: a VideoPort miniport. It drives the virtio GPU in 2D
  mode through the shared VirtioLib: one `B8G8R8X8` scanout resource backed
  by a framebuffer in guest RAM.
- **`viogpuxpdd.dll`**: a GDI display driver. The primary surface is a GDI
  bitmap over that framebuffer, so GDI does all the drawing. The driver hooks
  each drawing call only to record the bounding box it touched, in memory
  shared with the miniport.

A 16 ms timer in the miniport takes that box and sends
`TRANSFER_TO_HOST_2D` + `RESOURCE_FLUSH` for it, so the display driver never
makes a round trip to the host per drawing call. The device runs without
queue interrupts; the miniport reaps completions by polling.

What this driver does not do:

- **No 3D, no Aero.** Windows 7 turns off Aero for any XPDM driver, so the
  desktop uses the Basic theme.
- **No automatic resizing.** The modes are the host's preferred size at boot
  plus the standard sizes that fit the framebuffer (by default up to
  2560×1600, or larger when the host asks for it). Resizing the UTM window
  does not change the guest resolution; pick a size in *Screen Resolution*.
  The `vgpusrv`/`viogpuap` helpers use Windows 8+ APIs and are not shipped.
- **No hardware cursor.** GDI draws the pointer.
- **x64 only.** The source has nothing x64-specific, but only x64 is built
  and packaged.

### Building

Windows 7 targets need a WDK no newer than **10.0.19041** (Windows 10,
version 2004). The 10.0.22000 and later kits cannot target Windows 7, and the
projects stop with an error if they are given one. Use either:

- the **EWDK for Windows 10, version 2004**: run `build.bat` from its
  `LaunchBuildEnv.cmd` prompt, or
- **Visual Studio 2019** with the **WDK for Windows 10, version 2004**
  installed. `build.bat` finds VS2019 with `vswhere` for the Win7 build even
  when a newer Visual Studio is also installed.

```
build.bat viogpu7
build.bat viogpuxp
```

These are the same as `build.bat viogpu7 Win7 x64` and so on; `build.bat all
Win7` builds both. Each driver has its own solution (`viogpu7\viogpu7.sln`,
`viogpuxp\viogpuxp.sln`) and both packages go to `Install\Win7\amd64\`, a Debug
build to `Install_Debug\Win7\amd64\`:

- `viogpu7`: `viogpu7.sys`, `viogpu7um.dll`, `viogpu7.inf`, `viogpu7.cat`
  and `enable-aero.cmd`;
- `viogpuxp`: `viogpuxp.sys`, `viogpuxpdd.dll`, `viogpuxp.inf` and
  `viogpuxp.cat`.

The catalogs are made with `Inf2Cat /os:7_X64`. To use one particular
installed kit, set `VIOGPU7_WDK_VERSION` or `VIOGPUXP_WDK_VERSION`, for
example to `10.0.19041.0`.

`tools\win7\build-clang.sh` builds the same packages with clang on macOS or
Linux for testing; see [tools/win7/README.md](tools/win7/README.md).

### Signing

Windows 7 checks kernel-mode signatures with SHA-1 unless the SHA-2 updates
(KB3033929, KB4474419) are installed. Sign with a SHA-1 file digest so the
package loads on an unpatched Windows 7:

```
signtool sign /fd SHA1 /f build\VirtIOTestCert.pfx Install\Win7\amd64\viogpu7.sys
signtool sign /fd SHA1 /f build\VirtIOTestCert.pfx Install\Win7\amd64\viogpu7um.dll
signtool sign /fd SHA1 /f build\VirtIOTestCert.pfx Install\Win7\amd64\viogpu7.cat
```

For `viogpuxp`, sign `viogpuxp.sys`, `viogpuxpdd.dll` and `viogpuxp.cat` the
same way.

### Installing

1. Give the VM a **virtio-gpu** display device: `virtio-vga` or
   `virtio-gpu-pci` (in QEMU, `-vga none -device virtio-vga`). Windows 7 has
   no ARM64 version, so on Apple silicon the VM is an emulated x86_64
   machine, in UTM or QEMU.
2. In the guest, enable test signing (`bcdedit /set testsigning on`) and
   reboot. Add `VirtIOTestCert.cer` to the machine `Root` and
   `TrustedPublisher` stores. On a fresh Windows 7 the `TrustedPublisher`
   store may not exist yet, so pass `-f`:

   ```
   certutil -f -addstore Root VirtIOTestCert.cer
   certutil -f -addstore TrustedPublisher VirtIOTestCert.cer
   ```

3. Install the package. The Windows 7 `pnputil` syntax is:

   ```
   pnputil -i -a viogpu7.inf
   ```

   This needs the signed catalog from [Signing](#signing-1). Without a
   catalog that Windows trusts, the package ranks as unsigned
   (`0x80f9…`) and Windows keeps the inbox *Standard VGA Graphics Adapter*
   (`0x00fe…`), and `pnputil` reports *No more data is available*. In that
   case install from Device Manager: update the *Standard VGA Graphics
   Adapter*, choose *Browse my computer*, *Let me pick*, *Have Disk...*, and
   pick the INF.
4. Reboot. The adapter shows as *Red Hat VirtIO GPU (Windows 7 WDDM)* (or
   *(Windows 7 XPDM)* for `viogpuxp`), and *Screen Resolution* lists the
   modes.

If the display stays black, boot with F8 into *Enable low-resolution video*,
which starts the standard VGA driver instead. To see the drivers' messages in
DebugView or a kernel debugger, set the `REG_DWORD` value `0xF` under
`HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Debug Print Filter`:
named `DEFAULT` for `viogpu7`, `IHVVIDEO` for `viogpuxp`.

### Turning on Aero (viogpu7)

Windows 7 turns Aero on only after the Windows Experience Index rates the
graphics, and a CPU renderer in a VM does not pass that test. Tell the
Desktop Window Manager to skip it, as each user who wants Aero:

1. Copy `enable-aero.cmd` from the package to the guest and run it from an
   elevated command prompt. It sets
   `HKCU\Software\Microsoft\Windows\DWM\CompositionPolicy` to `2` and
   restarts the *Desktop Window Manager Session Manager* service.
   (`enable-aero.cmd /undo` removes the setting.)
2. In *Control Panel*, *Personalization*, pick an Aero theme, for example
   *Windows 7*.

After a few minutes Windows may notice the low frame rate and ask *Do you
want to change the color scheme to improve performance?* Choose *Keep the
current color scheme, and don't show this message again*; the first choice
turns Aero off until the next logon.

To check, look for translucent window borders, or press Win+Tab for Flip 3D. If the theme list shows only *Basic and High Contrast
Themes*, see [Troubleshooting](#troubleshooting).

## Troubleshooting

- **The `viogpu3d` build warns that `VIOGPU_UMD_DIR` is not set and produces no
  package**: that is the kernel-only build. Build the user-mode drivers and
  point `VIOGPU_UMD_DIR` at a directory that holds them.
- **The `viogpu3d` build fails with `VIOGPU_UMD_DIR: ... is missing`**: the
  directory lacks a required file or half of an optional pair. See
  [With the user-mode drivers](#with-the-user-mode-drivers).
- **`build.bat` cannot find MSBuild**: install Visual Studio 2022 with the WDK,
  or run `build.bat` from an EWDK or Developer Command Prompt.
- **An x64-emulated app fails to load the UMD on ARM64** (for example,
  `ERROR_BAD_EXE_FORMAT`): the package holds the native-arm64 UMD only. Add
  the ARM64X pairs to `VIOGPU_UMD_DIR`.
- **A 32-bit app falls back to WARP or fails device creation on an x64 or
  ARM64 guest**: the package has no `neptune_umd_x86.dll`, so no
  `UserModeDriverNameWow` was written. Add `neptune_umd_x86.dll` to
  `VIOGPU_UMD_DIR`.
- **`pnputil` reports that the certificate chain is not trusted**: the test
  certificate must be in both the `Root` and `TrustedPublisher` machine stores.
- **Windows 7 with `viogpu7`: no Aero themes, or "the color scheme has been
  changed to Windows 7 Basic"**: `CompositionPolicy` is not set for this user
  (run `enable-aero.cmd`). Also check that
  `HKLM\SYSTEM\CurrentControlSet\Control\Video\{...}\0000\HardwareInformation.MemorySize`
  is 256 MB (`0x10000000`): the driver writes it when DWM's device is created,
  and DWM will not compose below 30 MB. The *Desktop Window Manager* entries
  in the Application event log say why it turned composition off.
- **Windows 7 with `viogpu7`: a 32-bit application cannot create a
  Direct3D 9 device**: expected; only the 64-bit user-mode driver exists.
- **Windows 7 with `viogpu7`: the display stays black after the reboot**:
  boot with F8 into *Enable low-resolution video*, then roll back the driver
  or install `viogpuxp`. Kernel driver messages go to the kernel debugger; set
  `DebugLevel` (`REG_DWORD`, 1–5) under
  `HKLM\SYSTEM\CurrentControlSet\Services\viogpu7\Parameters` for more.
