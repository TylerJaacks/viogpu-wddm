# viogpu7: design notes

`viogpu7` is the WDDM 1.1 driver for Windows 7 x64. It brings up Aero (the
Desktop Window Manager's composited desktop) on a VirtIO GPU, which QEMU
exposes as a 2D-only device. Building, installing and enabling Aero are
covered in the [top-level README](../README.md#windows-7). This file is for
people changing the driver.

## Pieces

| File | Role |
| --- | --- |
| `driver.cpp` | `DriverEntry`, the DDI table, thin DDI wrappers, debug output |
| `viogpu7.cpp`, `viogpu7.h` | the adapter: virtio device, modes, VidPN, pointer, escapes |
| `viogpu7_ddi.cpp` | the WDDM 1.1 rendering DDIs: allocations, devices and contexts, `Render`, `Present`, `Patch`, `BuildPagingBuffer` |
| `viogpu7_engine.cpp` | the "GPU": a memory segment in guest RAM, an aperture, and a worker that runs submitted batches on the CPU |
| `viogpu7_wddm.h` | segment and aperture layout, allocation and batch formats shared by the DDIs and the engine |
| `viogpu7_virgl.cpp`, `viogpu7_virgl.h` | host rendering: virgl contexts, host textures for allocations, running the UMD's command streams; the header is the stream format both drivers share |
| `viogpu7_gl.cpp`, `viogpu7_gl.h` | test-only escapes that drive virgl directly (`tools/win7/virgltest.c`) and report whether the host has 3D |
| `win7compat.h` | force-included everywhere: Windows 7 fixes for the shared `common\` code |
| `umd\` | `viogpu7um.dll` and `viogpu7um32.dll`, the 64- and 32-bit Direct3D 9 user-mode drivers |

### Kernel-mode driver

WDDM 1.1 has no display-only model, so `viogpu7` is a full WDDM driver
with one node and one engine. There is no GPU behind it. The engine is a
worker in the kernel driver: `SubmitCommand` queues a batch, the worker runs
it on the CPU (fills, transfers, blits between allocations, flips), then
reports the fence through a DPC as if an interrupt had fired.

Memory is two segments:

- a **memory segment** of 8–128 MB, the largest physically contiguous block
  of guest RAM the driver can get at start;
- a **256 MB aperture** over system memory, which `MAP_APERTURE_SEGMENT`
  pages map into.

The primary surface is a host resource. On a flip or present to the
primary, the engine copies the frame into it, then sends
`TRANSFER_TO_HOST_2D` and `RESOURCE_FLUSH`.

### User-mode driver

`viogpu7um.dll` is a software Direct3D 9 driver, written for what DWM needs.
It links only `kernel32` and has no C runtime; `v7um_rt.c` supplies the
little it uses.

- `v7um_main.c`: `OpenAdapter`, caps, resources, state, shaders, draws,
  `Present`, `Blt`, queries, locks.
- `v7um_shader.c`: a parser and interpreter for `vs_1_1`–`vs_3_0` and
  `ps_1_x`–`ps_3_0` bytecode. It runs four lanes at once (a 2×2 pixel quad,
  for derivatives) with execution masks for flow control.
- `v7um_draw.c`: vertex fetch, clipping (the frustum and six user clip
  planes), a triangle rasterizer, texture sampling, depth/stencil, blending,
  the fixed-function pixel path, `Clear`, `ColorFill` and `Blt`.
- `v7um_fmt.c`: the format table (the `FORMATOP`s reported to the runtime)
  and pixel conversions.
- `v7um_vg.c`: host rendering. Draws, clears and blits become virgl
  commands; see [Hardware rendering](#hardware-rendering-through-virgl).
- `v7um_video.c`: YUV surfaces and the DXVA2 video processor.
- `v7um_ffp.c`: fixed-function draws as generated `vs_2_0`/`ps_2_0`
  bytecode, for host rendering.

The same sources build `viogpu7um32.dll` for 32-bit applications (WOW64).
`v7um_rt.c` supplies the 64-bit division helpers a 32-bit build needs, and
`viogpu7um.def` exports `OpenAdapter` undecorated.

Every render target, texture that DWM shares, and the primary is a WDDM
allocation. The UMD renders into allocations it maps with `pfnLockCb`. A
present becomes a `pfnPresentCb` that the kernel driver turns into an engine
blit or flip.

DWM in Windows 7 uses Direct3D 10.1 at feature level 9 (`d3d10level9.dll`),
which runs on top of the Direct3D 9 DDI. It tries level 9_3 first.

## Windows 7 requirements that are not documented

These were found by reading the Windows 7 `d3d9.dll`, `d3d10level9.dll`,
`dwmcore.dll` and `dxgkrnl.sys` with public symbols. Each one, when missing,
fails without an error message: the Direct3D 9 HAL is quietly unavailable,
or DWM stays off. Check this list before changing caps, formats or modes.

- **The ARGB format group.** `d3d9.dll` accepts
  `FORMATOP_MEMBEROFGROUP_ARGB` only on `R5G6B5`, `X1R5G5B5`, `A1R5G5B5`,
  `R8G8B8`, `X8R8G8B8`, `A8R8G8B8` and `A2R10G10B10`. The flag on any other
  format (it was on `A4R4G4B4`) drops the whole HAL:
  `GetDeviceCaps(D3DDEVTYPE_HAL)` returns `D3DERR_NOTAVAILABLE`.
- **Caps the HAL check requires.**
  - `D3DCAPS9.Caps2` must have bit `0x200`.
  - With `VertexShaderVersion` ≥ 2.0, `PrimitiveMiscCaps` must have `0x2000`.
  - With `NumSimultaneousRTs` > 1, `MaxUserClipPlanes` must be at least 6.
- **Source modes in both formats.** The kernel driver offers every mode as
  `A8R8G8B8` *and* `X8R8G8B8`. The Direct3D 9 runtime counts only
  `X8R8G8B8` modes, and with only `X8R8G8B8` modes `dxgkrnl` never commits
  a VidPN.
- **Feature level 9_3.** `d3d10level9` needs `FORMATOP_SRGBREAD` on DXT1,
  DXT2 and DXT4, `vs_3_0`, and `ps_2_x` caps (`PS20Caps` `0x1F`, 32
  temporaries, 512 instruction slots).
- **Reported video memory.** DWM picks its quality tier from
  `HardwareInformation.MemorySize` under the adapter's registry key. Under
  about 30 MB it does not compose at all. `dxgkrnl` overwrites the value the
  INF writes, so the kernel driver writes it again when a device is created
  (`PublishMemorySize`, 256 MB).
- **Refresh rate.** `DescribeAllocation` for the primary must report the
  mode's refresh rate (60/1). Anything else makes DXGI fail fullscreen and
  DWM present with `DXGI_ERROR_MODE_CHANGE_IN_PROGRESS`.
- **Flips without DMA data.** DWM's flips reach `Present` with no DMA buffer
  private data. `Present` must succeed for them; the new primary arrives
  through `SetVidPnSourceAddress`.
- **The WinSAT assessment.** DWM composes only after WinSAT has rated the
  graphics, and software rendering in an emulated VM does not pass.
  `HKCU\Software\Microsoft\Windows\DWM\CompositionPolicy = 2` skips the
  check. The setting is per user, so the INF cannot set it;
  `enable-aero.cmd` does.

One compiler note for the UMD: clang turns the `__stosb` and `__movsb`
intrinsics back into calls to `memset` and `memcpy`. In a DLL without a C
runtime, `memset` itself is built from them, so the call recurses. Under
clang, `v7um_rt.c` therefore uses inline assembly.

## Debugging

- **Kernel driver.** It prints with `DbgPrint(level, (...))` (`trace.h`),
  without WPP. A Release build prints errors only, and a Debug build prints
  information too. A `DebugLevel` DWORD under
  `HKLM\SYSTEM\CurrentControlSet\Services\viogpu7\Parameters` (1–5) overrides
  the level when the driver loads. Output goes to the kernel debugger, under
  the `DEFAULT` debug print filter. The clang test build (`DEBUG=1
  tools/win7/build-clang.sh`) sends it to QEMU's debug console at port
  `0xE9` instead.
- **User-mode driver.** It logs through the kernel driver: a
  `D3DKMTEscape` of type `0x700` carries a line of text, which the kernel
  driver prints as `um: ...`. A Release build logs only failures. Build with
  `V7_DEBUG=1` (the Debug configuration does) for start-up details and a
  vectored exception handler that logs faults inside the DLL.
- **Test kit.** `tools/win7` builds the drivers with clang on macOS or
  Linux, and runs them in a QEMU Windows 7 VM with screenshots. It also has
  tests that check pixels: `d3d9test.exe` and `d3d9test32.exe` (the HAL,
  caps, shader models 1–3, loops, mipmaps, cube maps), `ddtest.exe`
  (DirectDraw 7, Direct3D 7 and 8), `dxvatest.exe` (YUV surfaces and the
  DXVA2 video processor) and `virgltest.exe` (the host 3D path). See [tools/win7/README.md](../tools/win7/README.md).

## Limits

- **Performance without host 3D.** On a 2D-only VirtIO GPU every pixel is
  shaded on the CPU. In an emulated x86_64 VM (QEMU TCG) DWM composes at
  roughly 1–8 frames per second. With `virtio-vga-gl` (UTM on macOS), draws
  run on the host GPU instead; see below.
- **No video decoding.** DXVA2 offers a video processor (color conversion
  and scaling) but no decoder: virgl's video support passes through only to
  VA-API on a Linux host, and there is none on macOS. Players decode on the
  CPU.
- **Direct3D 9 only.** There are no Direct3D 10/11 DDIs. Direct3D 10.1 works
  only at feature levels 9_x, through `d3d10level9`, which is what DWM uses.
- **One display.** One VidPN source and target.
- **Queries.** Event, occlusion, timestamp (with frequency and disjoint)
  and vertex-cache queries. An event query is always signaled. On a GLES
  host (ANGLE) occlusion is "any samples passed", which virgl reports as
  1024 samples, not the real count. Timestamps are the CPU's performance
  counter when the runtime hands the query to the driver (GLES has no timer
  queries), not GPU time.

## Hardware cursor

The pointer goes through the virtio-gpu cursor queue, so the host draws it
(in UTM, as the SPICE cursor) and Windows does not paint it into the
desktop. The driver offers a 64×64 cursor in color, masked-color and
monochrome forms and converts each to the 64×64 A8R8G8B8 image virtio-gpu
takes. An overlay cannot invert the screen, so monochrome "invert" pixels
(the text I-beam) are drawn black and masked-color XOR pixels opaque.
Windows passes the image's top-left corner, which goes negative near the
left and top edges; virtio-gpu wants the hotspot, so the driver adds it.
Hidden means a cursor command with resource 0. `HWCursor` = 0 in the
driver's registry key turns it off (Windows then draws the pointer).

## Hardware rendering through virgl

On a VirtIO GPU with 3D (`virtio-vga-gl`, which UTM provides on macOS,
rendering through ANGLE on Metal), the UMD sends its draws to the host GPU.
Without 3D, or for anything the host path does not cover, the CPU renderer
does the work as before. The UMD logs `host rendering on (virgl)` for each
device that uses the host.

In the test VM DWM composes at 15–28 frames per second on the host, against
1–2 on the CPU renderer, with no draw left on the CPU.

**Design.**

- **One host texture per allocation, backed by the allocation itself.** The
  kernel driver creates a virgl texture (`RESOURCE_CREATE_3D`) for every
  allocation whose format the host can use. Its backing is the allocation's
  own memory: the contiguous segment, or the aperture pages.
  `TRANSFER_TO/FROM_HOST_3D` moves pixels between guest memory and the
  host texture with a copy on the host. When VidMm moves an allocation, the
  backing is attached again.
- **Textures with levels or faces.** Direct3D 9 gives each mip level and
  cube face its own allocation. The kernel driver also keeps one host
  texture for the whole set (a *group*: mips, cube, or volume), copies
  changed members into it before a submission that samples it
  (`SyncGroups`), and the UMD samples the group.
- **Coherency.** Each allocation is *guest-dirty* after a CPU write (an
  engine blit, fill or transfer, or a user-mode lock for writing) and
  *host-dirty* after the GPU rendered to it. A submission uploads the
  guest-dirty allocations it uses. Before a CPU lock of a host-dirty one, the
  UMD submits a read-back and `pfnLockCb` waits for it.
- **Submission.** The UMD encodes virgl commands into the DMA command buffer
  (`viogpu7_virgl.h` describes the layout) and calls `pfnRenderCb`. Resource
  handles in the stream are allocation-list indices. `Render` copies the
  stream into a `V7_OP_VIRGL` engine op; the worker uploads, patches the
  handles to host resource IDs and sends `SUBMIT_3D`, in order with the CPU
  ops and retired by the same fences. Windows 7 calls `Render` with the
  device handle, so each device is one virgl context.
- **Vertex, index and constant data** go inline (`RESOURCE_INLINE_WRITE`)
  into a 4 MB host buffer per device. Constants are sent only when they
  changed.
- **Scanout.** A host-dirty primary is scanned out from its host texture;
  nothing is copied.
- **Shaders.** `v7um_shader.c` translates Direct3D 9 bytecode to TGSI text:
  `vs_1_1`–`vs_3_0` and `ps_1_1`–`ps_3_0`, including `ps_1_x` texture
  addressing, loops (`rep`, `loop`, `aL`), `break`, `if`, predicates and
  vertex texture fetch. Vertex shaders get a half-pixel offset and a
  Direct3D-to-GL depth remap appended.
- **Video.** YUY2, UYVY and NV12 surfaces are host textures of a matching
  plain format (`V7VgHostShape`). The DXVA2 video processor and
  `StretchRect` from YUV draw them with a shader that filters luma and
  chroma and converts with BT.601 or BT.709.

**Fixed function.** The Windows 7 runtime emulates most of the
fixed-function pipeline itself, for Direct3D 9 and for DirectDraw/Direct3D
7 devices alike: it sends shaders of its own (transform, lighting, the
texture stages), which take the shader path above. What reaches the driver
without a shader, chiefly pre-transformed (`XYZRHW`) vertices, gets a
generated shader pair (`v7um_ffp.c`, cached by state): screen positions back
to clip space, vertex colors, per-stage texture coordinates, texture
matrices (not for `XYZRHW`, as in Direct3D) and projection, and all the
`D3DTOP` texture-stage operations. With `XYZRHW` vertices a vertex shader
the runtime left bound is ignored unless it reads `POSITIONT`.
`pfnSetLight`, `pfnCreateLight`, `pfnDestroyLight` and `pfnSetMaterial`
only keep their state; the driver does not light.

**Instancing.** The stream flagged `D3DSTREAMSOURCE_INDEXEDDATA | n` gives
the instance count of the draw; each element of a stream flagged
`D3DSTREAMSOURCE_INSTANCEDATA | d` gets instance divisor `d`, and only the
instances' elements are uploaded (from 0, not the draw's vertex range). The
CPU renderer runs the vertex stage once per instance.

**Occlusion queries.** Each device has 64 query slots: the kernel driver
backs one host buffer (`VIRGL_BIND_CUSTOM`) per slot with a 64-byte piece
of one page, and the stream names a slot by relocation (`0x8000 | slot`).
A query takes a fresh slot at Begin; End sends `END_QUERY` and a
non-waiting `GET_QUERY_RESULT`. The host keeps the result host-side, so
the `V7GL_OP_QUERY` escape zeroes a slot on both sides at Begin and copies
it back (`TRANSFER_FROM_HOST`) to read it. A result not in yet makes
`GetQueryData` send one waiting `GET_QUERY_RESULT`, flush and return
`S_FALSE` (the runtime turns `D3DERR_WASSTILLDRAWING` into `E_FAIL`). Draws
the CPU renderer makes are counted on the CPU and added.

**What stays on the CPU.** The vs_3_0 stream frequency divider without the
instancing flags, and shaders the translator rejects (the UMD logs `draw on
the CPU` with the reason). Results are the same, just slower.

**Host quirks (ANGLE on Metal).** No BGRX render targets, so `X8R8G8B8`
surfaces are `B8G8R8A8` on the host and samplers force alpha to 1. No BGRA
vertex format: `D3DCOLOR` vertex data is swizzled to RGBA on upload. A
fragment shader must not declare color outputs it does not write. virgl
rejects buffers with combined bind flags. DWM's indexed draws claim 20,001
vertices; the UMD scans the indices for the real range, uploads only those
vertices and rebases the indices to them (an index bias, base vertex, made
UTM's virglrenderer reject the draw: `failed to dispatch DRAW_VBO: 22`).
