# Windows 7 test kit

Builds `viogpu7` and `viogpuxp` without Windows, and tests them in a Windows 7
x64 VM under QEMU. It was used to develop both drivers on an Apple silicon
Mac, where Windows 7 runs only as an emulated x86_64 guest (QEMU TCG).

The scripts are written for **macOS**: `data.sh` uses `hdiutil` and
`diskutil`. `build-clang.sh` also runs on Linux.

Release packages come from the WDK build (`build.bat viogpu7`); see the
[top-level README](../../README.md#windows-7). This kit is for development
and testing.

## Contents

| File | Purpose |
| --- | --- |
| `build-clang.sh` | builds `viogpu7` (both UMDs), `viogpuxp` or a test program with clang-cl and lld-link |
| `clang_intrin.c` | port I/O and CR8 intrinsics, which clang-cl emits as calls |
| `sign.sh` | test-signs a package's `.sys` and `.dll` files (SHA-1) with `build/VirtIOTestCert.pfx` |
| `d3d9test.c` | a guest program that checks the Direct3D 9 HAL: adapter, caps, modes, device creation, draws with shader models 1–3, loops, mipmaps and cube maps, fixed-function draws (XYZRHW edges, texture stages, texture matrices, projection, lighting), instancing (instance count and divisor), and occlusion and timestamp queries, with readback; built 64-bit and 32-bit (`d3d9test32.exe`) |
| `ddtest.c` | a 32-bit guest program that checks DirectDraw 7 (fills, blits, locks), Direct3D 7 (including a lit draw) and Direct3D 8 |
| `dxvatest.c` | a guest program that checks YUV surfaces and the DXVA2 video processor (YUY2, UYVY, NV12) |
| `virgltest.c` | a guest program that drives virgl directly through the test escapes |
| `vm/run.sh` | starts the VM: `install` (from the ISO) or `boot` |
| `vm/make_unattend.py` | writes the `autounattend.xml` for an unattended install |
| `vm/data.sh` | creates and mounts `data.img`, the FAT32 disk that carries scripts and packages in and logs out |
| `vm/cycle.sh` | one test run of a package: revert, stage, boot, install, check, collect |
| `vm/features.sh` | drives the Aero features through QMP input and takes screenshots |
| `vm/cursor.sh` | moves the pointer to known places (corners, a text field) for checking the hardware cursor against a debug build's log |
| `vm/qmp.py` | QMP client: screenshots, keys, typing, mouse |
| `vm/readlog.py` | prints a guest log that mixes ANSI and UTF-16 text |
| `vm/payload/` | the guest side: `specialize.cmd`, `firstlogon.cmd`, `check.cmd`, `forceinst.ps1`, `modes.ps1`, `aero.ps1` |

Everything the kit creates or downloads stays out of git, in `temp/` at the
repository root:

```
temp/
  sdk/                          the WDK and SDK, unpacked from NuGet (below)
  out/<target>/                 build-clang.sh output
  Windows 7 Ultimate x64.iso    your install media (WIN7_ISO to use another path)
  Product Key.txt               its product key, read by make_unattend.py
  vm/                           win7.qcow2, data.img, unattend.iso, logs/, shots/
```

## Prerequisites

```
brew install llvm lld qemu osslsigncode
```

**The WDK and SDK headers and libraries.** Unpack the x64 WDK and the
Windows SDK NuGet packages (10.0.26100.6584 was used) into `temp/sdk`:

```
mkdir -p temp/sdk/dl && cd temp/sdk/dl
for p in microsoft.windows.wdk.x64 microsoft.windows.sdk.cpp microsoft.windows.sdk.cpp.x64 microsoft.windows.sdk.cpp.x86; do
  curl -L -o $p.nupkg https://www.nuget.org/api/v2/package/$p/10.0.26100.6584
done
cd .. && unzip -q dl/microsoft.windows.wdk.x64.nupkg -d wdk.x64 \
      && unzip -q dl/microsoft.windows.sdk.cpp.nupkg -d sdk.cpp \
      && unzip -q dl/microsoft.windows.sdk.cpp.x64.nupkg -d sdk.cpp.x64 \
      && unzip -q dl/microsoft.windows.sdk.cpp.x86.nupkg -d sdk.cpp.x86
```

The x86 package has the import libraries for the 32-bit UMD and tests.

`VIOGPU_WIN7_SDK` points the build at another directory, and
`VIOGPU_WIN7_KIT` at another kit version. The 10.0.26100 headers still
describe the WDDM 1.1 DDI; the build pins the target to Windows 7 itself
(`_WIN32_WINNT=0x0601`, `DXGKDDI_INTERFACE_VERSION=0x2005`).

## Building

```
tools/win7/build-clang.sh viogpu7      # temp/out/viogpu7: viogpu7.sys, viogpu7um.dll, viogpu7.inf
tools/win7/build-clang.sh viogpuxp     # temp/out/viogpuxp
tools/win7/build-clang.sh d3d9test     # temp/out/d3d9test/d3d9test.exe
```

The default is a release build. `DEBUG=1` makes a checked build (`DBG=1`):
the kernel driver then prints at the *information* level, and to QEMU's
debug console (port `0xE9`, which `run.sh` writes to `temp/vm/debugcon.log`)
rather than to a kernel debugger. Each build gives the INF a new `DriverVer`
build number, so Windows takes it as a newer package. The packages have no
catalog; `cycle.sh` installs them anyway (below).

## The VM

### One-time setup

1. Put the Windows 7 x64 ISO and a text file with its product key in
   `temp/` (names above).
2. Write the unattend file and its ISO, and create the data disk:

   ```
   python3 tools/win7/vm/make_unattend.py temp/vm/unattend
   hdiutil makehybrid -iso -joliet -o temp/vm/unattend.iso temp/vm/unattend
   tools/win7/vm/data.sh create
   ```

3. Install. It needs no input, but under TCG it is slow:

   ```
   tools/win7/vm/run.sh install
   ```

   Setup creates the local account `tester` (password `tester`) with
   automatic logon. `specialize.cmd` turns on test signing and trusts the
   test certificate. `firstlogon.cmd` records the display state and
   registers `check.cmd` to run at every later logon, then reboots.

4. When the guest is back at the desktop, shut it down from the guest and
   take the snapshot that every test run starts from:

   ```
   qemu-img snapshot -c wddm-stage1 temp/vm/win7.qcow2
   ```

The data disk folder is named `viogpuxp-test`, a name fixed in the guest by
the unattended install.

### A test run

```
tools/win7/build-clang.sh d3d9test     # once
tools/win7/build-clang.sh viogpu7
tools/win7/vm/cycle.sh temp/out/viogpu7 run1
```

`cycle.sh` reverts the disk to `wddm-stage1`, test-signs the package, and
copies it with the guest scripts to the data disk. It then boots the VM and
accepts Windows' *install this driver software anyway?* prompt. `check.cmd`
force-installs the package on the virtio GPU (`forceinst.ps1`) and reboots.
After that reboot it records the adapter, the driver service and the modes
(`modes.ps1` also switches between modes), runs `d3d9test.exe`, and runs
`aero.ps1`, which turns on Aero for `tester` and records whether DWM
composes. Then it powers off.

A run takes 10–15 minutes. Results:

- `temp/vm/logs/run1/`: `check1.log`, `d3d9test.log`, `aero.log`,
  `setupapi.dev.log`, the CodeIntegrity and System event logs;
- `temp/vm/shots/run1-*.png`: screenshots every 20 seconds;
- `temp/vm/debugcon.log`: kernel driver output (with a `DEBUG=1` build).

`cycle.sh` prints a summary at the end. In a good `viogpu7` run, the
`d3d9` lines show `GetDeviceCaps(HAL) 0x00000000` and `CreateDevice ...
0x00000000`, and `aero.log` ends with `enabled=True` and `opaque=False`.

Options, as environment variables: `SNAP=` (another snapshot, or `none`),
`SHOTS=` (the number of screenshots), `HOLD=1` (keep the guest running after
the checks) and `FEATURES=` (a script to run against the running guest).

### Aero features

```
HOLD=1 SHOTS=13 FEATURES=tools/win7/vm/features.sh tools/win7/vm/cycle.sh temp/out/viogpu7 feat1
```

`features.sh` opens two Notepad windows, then exercises the following and
takes a screenshot of each (`temp/vm/shots/feat1-NN-*.png`):

- Snap with Win+Left/Right/Up/Down, and by dragging a title bar to the
  left and top edges;
- Aero Peek, both hovering over *Show desktop* and with Win+Space;
- Alt+Tab;
- Flip 3D;
- taskbar thumbnails.

Then it shuts the guest down. Windows may put up its *change the color
scheme to improve performance?* prompt partway through (DWM measures the
frame rate); it takes the focus, so the steps after it can miss. Check the
screenshots. The guest lags its input by seconds, so the
script waits 15–25 seconds between steps.

Aero Shake is driven by `qmp.py shake`, which sends the whole drag over one
QMP connection. A QMP screenshot of a GL display is black, so
`winprobe.exe` (started by `check.cmd`) logs the windows' state to
`logs\winprobe.log`: the shake minimizes the other windows reliably;
restoring them with a second shake works only sometimes from synthetic
input, which is why the script tries twice.

### Driving the VM by hand

With the VM running (`run.sh boot`, or a `HOLD=1` cycle):

```
python3 tools/win7/vm/qmp.py shot temp/vm/shots/now.png
python3 tools/win7/vm/qmp.py keys meta_l-r        # Win+R
python3 tools/win7/vm/qmp.py type notepad
python3 tools/win7/vm/qmp.py keys ret
python3 tools/win7/vm/qmp.py click 512 384
```

Run `data.sh mount` to read the logs on the data disk, and `data.sh unmount`
before booting again. QEMU must not have the disk open while the host has it
mounted.

## Hardware rendering (virgl) in UTM

Homebrew's QEMU has no `virtio-vga-gl`. UTM's bundled QEMU does: virgl
renders through ANGLE on Metal, and with it the drivers render on the host
GPU (see [viogpu7/README.md](../../viogpu7/README.md#hardware-rendering-through-virgl)).
`cycle-utm.sh` runs a package in such a VM; with the default `REPLACE=1` it
swaps the driver files in place instead of reinstalling.

A UTM VM for this is a bundle in
`~/Library/Containers/com.utmapp.UTM/Data/Documents/<name>.utm`. Its
`Data/` holds `win7.qcow2` (a copy of the test disk: `cp -c` clones it
instantly) and `data.img`, both listed as UTM IDE drives. The setup that works:

- Display hardware **`virtio-vga-gl`**.
- **PS/2 controller on.** Without it, a restart hangs: Windows resets the
  machine through the keyboard controller, which then does not exist.
- **Debug log off**, except to see host errors: it turns on virgl and ANGLE
  tracing (to `Data/debug.log`, where `vrend` lines report rejected
  commands) and slows rendering.
- No spaces in the bundle name. UTM splits the extra QEMU arguments at
  spaces.
- Extra QEMU arguments. UTM's QEMU runs sandboxed, so file paths and Unix
  sockets are out:

  ```
  -qmp tcp:127.0.0.1:4445,server=on,wait=off
  -chardev socket,id=dbgcon,host=127.0.0.1,port=4446,server=on,wait=off
  -device isa-debugcon,iobase=0xe9,chardev=dbgcon
  ```

UTM reads `config.plist` when it starts, so quit and reopen it after an
edit. Then run:

```
for t in d3d9test ddtest dxvatest virgltest; do tools/win7/build-clang.sh $t; done
DEBUG=1 tools/win7/build-clang.sh viogpu7
WAIT=420 FEATURES=tools/win7/vm/features.sh tools/win7/vm/cycle-utm.sh temp/out/viogpu7 gl1   # UTM_VM=name, default viogpu7-gl
```

In `Data/logs/gl1/`, `virgltest.log` ends with `RESULT: PASS` when the host
GPU cleared and drew with shaders the guest sent, and the other test logs
mark every pixel check `ok` or `WRONG`. `UDBG32=/DV7_DEBUG=1` traces the
32-bit UMD only, for a WOW64 program, without slowing DWM.

QMP screenshots of a GL display come back black. `qmp.py` takes
`QMP_SOCK=tcp:127.0.0.1:4445`. With `QMP_SHOT_DIR` it dumps a PPM there
(UTM's QEMU has no PNG support) and converts it, but the GL scanout is
still missing from the image.
