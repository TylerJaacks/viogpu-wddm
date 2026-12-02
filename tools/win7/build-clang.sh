#!/bin/sh
# build-clang.sh [viogpu7|viogpuxp|d3d9test|virgltest|ddtest|dxvatest|winprobe] -- cross-builds the Windows 7
# drivers on macOS or Linux with clang-cl and lld-link, against the WDK and
# Windows SDK headers and libraries unpacked from their NuGet packages.
#
# This is a development build for testing in a VM. The supported build is
# MSBuild with the WDK (build.bat ... Win7); see the README.
#
# Environment:
#   TRACE=1            with DEBUG=1: the UMD also logs its first calls, the
#                      TGSI of each shader and its first command streams
#   DEBUG=1            a checked build: DBG=1, and kernel traces go to the
#                      QEMU debug console (I/O port 0xE9) instead of the
#                      kernel debugger. Default: release.
#   VIOGPU_WIN7_SDK    the unpacked NuGet packages (default: temp/sdk; see
#                      tools/win7/README.md)
#   LLVM               directory with clang-cl and llvm-rc
#                      (default: /opt/homebrew/opt/llvm/bin)
#   LLD_LINK           lld-link (default: lld-link on PATH)
#   OUT                output directory (default: temp/out/<target>)
#
# This work is licensed under the terms of the BSD 3-Clause License. See the
# LICENSE file in the top-level directory. SPDX-License-Identifier: BSD-3-Clause
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
WHAT=${1:-viogpu7}
SDK=${VIOGPU_WIN7_SDK:-$REPO/temp/sdk}
KIT=${VIOGPU_WIN7_KIT:-10.0.26100.0}
WDK_INC="$SDK/wdk.x64/c/Include/$KIT"
SDK_INC="$SDK/sdk.cpp/c/Include/$KIT"
KLIB="$SDK/wdk.x64/c/Lib/$KIT/km/x64"
ULIB="$SDK/sdk.cpp.x64/c/um/x64"
ULIB32="$SDK/sdk.cpp.x86/c/um/x86"   # for the 32-bit (WOW64) UMD and test
LLVM=${LLVM:-/opt/homebrew/opt/llvm/bin}
CL="$LLVM/clang-cl"
RC="$LLVM/llvm-rc"
LINK=${LLD_LINK:-$(command -v lld-link || echo "$LLVM/lld-link")}
OUT=${OUT:-$REPO/temp/out/$WHAT}
OBJ="$OUT/obj"

[ -d "$WDK_INC" ] || { echo "WDK headers not found at $WDK_INC (set VIOGPU_WIN7_SDK)" >&2; exit 1; }
rm -rf "$OUT"; mkdir -p "$OBJ"

if [ "${DEBUG:-0}" = 1 ]; then
    KDBG="/DDBG=1"
    V7DBG="/DCOM_DEBUG=1 /DRHEL_DEBUG_PORT=((PUCHAR)0xE9)"
    UDBG="/DV7_STATS=1"   # the UMD logs frame timing through the kernel driver
    [ "${TRACE:-0}" = 1 ] && UDBG="$UDBG /DV7_TRACE=1" # and call traces, shaders, streams
else
    KDBG=""
    V7DBG=""
    UDBG=""
fi

# Kernel-mode compile, as the WDK's MSBuild toolset does for TargetVersion=Windows7.
KFLAGS="/nologo /c /kernel /W3 /O2 /Oy- /Gy /GF /GR- /Zp8 /Gz /Z7 /GS
        -Wno-microsoft-anon-tag -Wno-pragma-pack -Wno-ignored-pragma-intrinsic -Wno-unknown-pragmas
        -Wno-ignored-attributes -Wno-nonportable-include-path -Wno-microsoft-enum-forward-reference
        -Wno-incompatible-pointer-types -Wno-int-to-void-pointer-cast -Wno-unused-function -Wno-deprecated-declarations
        -fms-compatibility -fms-extensions --target=x86_64-pc-windows-msvc
        /D_WIN64 /D_AMD64_ /DAMD64 /DWIN32_LEAN_AND_MEAN=1 /DDEPRECATE_DDK_FUNCTIONS=1
        /D_WIN32_WINNT=0x0601 /DWINVER=0x0601 /DWINNT=1 /DNTDDI_VERSION=0x06010000 $KDBG
        /DNT_INLINE_IRQL=1 /DNT_INLINE_GET_CURRENT_IRQL=1
        /imsvc$WDK_INC/km/crt /imsvc$WDK_INC/km /imsvc$WDK_INC/shared /imsvc$SDK_INC/shared"
KLINK="/nologo /DRIVER /SUBSYSTEM:NATIVE,6.01 /RELEASE /NODEFAULTLIB /DEBUG:FULL
       /OPT:REF /OPT:ICF /MERGE:_TEXT=.text /SECTION:INIT,ERD /DYNAMICBASE /NXCOMPAT
       /MACHINE:X64 /LIBPATH:$KLIB"
RFLAGS="/nologo /I$WDK_INC/shared /I$WDK_INC/um /I$SDK_INC/um /I$SDK_INC/shared"
# User-mode compile without a C runtime (the UMD and d3d9test link kernel32 & co. only).
UFLAGS="/nologo /c /O2 /GS- /Gs1000000 /W3 /Z7 --target=x86_64-pc-windows-msvc -fms-compatibility -fms-extensions
        /D_WIN64 /D_AMD64_ /DAMD64 /DWIN32 /D_WIN32_WINNT=0x0601 /DWINVER=0x0601 /DNTDDI_VERSION=0x06010000
        -Wno-microsoft-anon-tag -Wno-pragma-pack -Wno-unknown-pragmas -Wno-ignored-attributes -Wno-nonportable-include-path
        -Wno-microsoft-enum-forward-reference -Wno-incompatible-function-pointer-types -Wno-unused-function
        /imsvc$SDK_INC/um /imsvc$SDK_INC/shared /imsvc$WDK_INC/um /imsvc$WDK_INC/shared /imsvc$WDK_INC/km/crt $UDBG"

# The same for 32-bit x86 (WOW64 processes)
UFLAGS32=$(echo "$UFLAGS" | sed -e 's/--target=x86_64-pc-windows-msvc/--target=i686-pc-windows-msvc \/arch:SSE2/' \
                               -e 's|/D_WIN64 /D_AMD64_ /DAMD64|/D_X86_ /Di386|')
# UDBG32="/DV7_DEBUG=1": extra defines for the 32-bit UMD only (tracing a WOW64 app)
# On x86 a DDI with the wrong signature unbalances the stack (__stdcall):
# report mismatched function pointers there.
UFLAGS32="$(echo "$UFLAGS32" | sed 's/-Wno-incompatible-function-pointer-types//') ${UDBG32:-}"

kcc() { "$CL" $KFLAGS "$@"; }
FAILED=""

# MSVC compiles port I/O and CR8 access as intrinsics; clang-cl emits calls.
kcc /Fo"$OBJ/clang_intrin.obj" -- "$HERE/clang_intrin.c"

virtiolib() {
    for f in VirtIOPCICommon VirtIOPCILegacy VirtIOPCIModern VirtIORing VirtIORing-Packed; do
        kcc /I"$REPO/VirtIO" /Fo"$OBJ/$f.obj" -- "$REPO/VirtIO/$f.c"
    done
}

# A fresh DriverVer for each build so the driver store takes it as a new
# package; the version's major.minor come from the INF.
stamp_inf() {
    build=$(( ($(date +%s) / 60) % 65000 ))
    sed -E "s|^(DriverVer *= *)[^,]*, *([0-9]+)\.([0-9]+)\..*|\1$(date +%m/%d/%Y), \2.\3.$build.0|" "$1" > "$OUT/$(basename "$1")"
    grep '^DriverVer' "$OUT/$(basename "$1")"
}

case "$WHAT" in
viogpu7)
    V7="$REPO/viogpu7"
    V7FLAGS="/I$V7 /I$REPO/common /I$REPO/shared /I$REPO/VirtIO /imsvc$WDK_INC/um /imsvc$SDK_INC/um
             /DDXGKDDI_INTERFACE_VERSION=0x2005 /DVIOGPU_WIN7=1 $V7DBG /FI$V7/win7compat.h /GR- /EHs-c-
             -Wno-c++11-narrowing"
    virtiolib
    for src in "$REPO"/common/baseobj.cpp "$REPO"/common/bitops.cpp "$REPO"/common/edid.cpp \
               "$REPO"/common/viogpu_idr.cpp "$REPO"/common/viogpu_pci.cpp "$REPO"/common/viogpu_pnp_fixup.cpp \
               "$REPO"/common/viogpu_queue.cpp "$V7"/*.cpp; do
        kcc /TP $V7FLAGS /Fo"$OBJ/$(basename "$src" .cpp).obj" -- "$src" || FAILED="$FAILED $(basename "$src")"
    done
    [ -z "$FAILED" ] || { echo "COMPILE FAILED:$FAILED" >&2; exit 1; }
    "$RC" $RFLAGS /I"$V7" /FO "$OBJ/viogpu7.res" -- "$V7/viogpu7.rc"
    "$LINK" $KLINK /ENTRY:GsDriverEntry /OUT:"$OUT/viogpu7.sys" /PDB:"$OUT/viogpu7.pdb" \
        "$OBJ"/*.obj "$OBJ/viogpu7.res" BufferOverflowK.lib ntoskrnl.lib hal.lib displib.lib

    # The Direct3D 9 user-mode driver
    UOBJ="$OBJ/umd"; mkdir -p "$UOBJ"
    for src in "$V7"/umd/*.c; do
        "$CL" $UFLAGS /Fo"$UOBJ/$(basename "$src" .c).obj" -- "$src" || FAILED="$FAILED $(basename "$src")"
    done
    [ -z "$FAILED" ] || { echo "COMPILE FAILED:$FAILED" >&2; exit 1; }
    "$RC" $RFLAGS /I"$V7" /FO "$UOBJ/viogpu7um.res" -- "$V7/umd/viogpu7um.rc"
    "$LINK" /nologo /DLL /NODEFAULTLIB /ENTRY:DllMain /SUBSYSTEM:WINDOWS,6.01 /DEBUG:FULL /OPT:REF /OPT:ICF \
        /DYNAMICBASE /NXCOMPAT /MACHINE:X64 /STACK:0x100000,0x10000 /OUT:"$OUT/viogpu7um.dll" /PDB:"$OUT/viogpu7um.pdb" \
        "$UOBJ"/*.obj "$UOBJ/viogpu7um.res" "$ULIB/kernel32.Lib"

    # ... and 32-bit, for WOW64 processes: viogpu7um32.dll
    UOBJ32="$OBJ/umd32"; mkdir -p "$UOBJ32"
    for src in "$V7"/umd/*.c; do
        "$CL" $UFLAGS32 /Fo"$UOBJ32/$(basename "$src" .c).obj" -- "$src" || FAILED="$FAILED $(basename "$src")(x86)"
    done
    [ -z "$FAILED" ] || { echo "COMPILE FAILED:$FAILED" >&2; exit 1; }
    "$RC" $RFLAGS /I"$V7" /DV7_UMD32=1 /FO "$UOBJ32/viogpu7um32.res" -- "$V7/umd/viogpu7um.rc"
    "$LINK" /nologo /DLL /NODEFAULTLIB /ENTRY:DllMain /SUBSYSTEM:WINDOWS,6.01 /DEBUG:FULL /OPT:REF /OPT:ICF \
        /DYNAMICBASE /NXCOMPAT /SAFESEH:NO /MACHINE:X86 /STACK:0x100000,0x10000 /EXPORT:OpenAdapter=_OpenAdapter@4 \
        /OUT:"$OUT/viogpu7um32.dll" /PDB:"$OUT/viogpu7um32.pdb" "$UOBJ32"/*.obj "$UOBJ32/viogpu7um32.res" \
        "$ULIB32/kernel32.Lib"
    stamp_inf "$V7/viogpu7.inf"
    ;;
viogpuxp)
    XP="$REPO/viogpuxp"
    virtiolib
    kcc /I"$REPO/VirtIO" /I"$XP/include" /I"$XP/miniport" /Fo"$OBJ/vgpu_hw.obj" -- "$XP/miniport/vgpu_hw.c"
    kcc /I"$XP/include" /I"$XP/miniport" /Fo"$OBJ/miniport.obj" -- "$XP/miniport/miniport.c"
    "$RC" $RFLAGS /I"$XP/include" /FO "$OBJ/viogpuxp.res" -- "$XP/miniport/viogpuxp.rc"
    "$LINK" $KLINK /ENTRY:GsDriverEntry /OUT:"$OUT/viogpuxp.sys" /PDB:"$OUT/viogpuxp.pdb" \
        "$OBJ"/VirtIO*.obj "$OBJ/vgpu_hw.obj" "$OBJ/miniport.obj" "$OBJ/viogpuxp.res" "$OBJ/clang_intrin.obj" \
        BufferOverflowK.lib ntoskrnl.lib hal.lib videoprt.lib
    # The display driver imports only from win32k.sys
    for f in enable draw; do
        "$CL" $KFLAGS /GS- /I"$XP/include" /I"$XP/display" /imsvc"$WDK_INC/um" /imsvc"$SDK_INC/um" \
            /Fo"$OBJ/$f.obj" -- "$XP/display/$f.c"
    done
    "$RC" $RFLAGS /I"$XP/include" /FO "$OBJ/viogpuxpdd.res" -- "$XP/display/viogpuxpdd.rc"
    "$LINK" $KLINK /DLL /ENTRY:DrvEnableDriver /OUT:"$OUT/viogpuxpdd.dll" /PDB:"$OUT/viogpuxpdd.pdb" \
        "$OBJ/enable.obj" "$OBJ/draw.obj" "$OBJ/viogpuxpdd.res" win32k.lib libcntpr.lib
    stamp_inf "$XP/viogpuxp.inf"
    ;;
d3d9test)
    "$CL" $UFLAGS /O1 /Fo"$OBJ/d3d9test.obj" -- "$HERE/d3d9test.c"
    "$LINK" /nologo /NODEFAULTLIB /ENTRY:entry /SUBSYSTEM:WINDOWS,6.01 /MACHINE:X64 /OUT:"$OUT/d3d9test.exe" \
        "$OBJ/d3d9test.obj" "$ULIB/kernel32.Lib" "$ULIB/User32.Lib" "$ULIB/d3d9.lib"
    # and a 32-bit build (WOW64): d3d9test32.exe, logging to logs\d3d9test32.log
    "$CL" $UFLAGS32 /O1 /DD3D9TEST32=1 /Fo"$OBJ/d3d9test32.obj" -- "$HERE/d3d9test.c"
    "$LINK" /nologo /NODEFAULTLIB /ENTRY:entry /SUBSYSTEM:WINDOWS,6.01 /MACHINE:X86 /SAFESEH:NO /OUT:"$OUT/d3d9test32.exe" \
        "$OBJ/d3d9test32.obj" "$ULIB32/kernel32.Lib" "$ULIB32/User32.Lib" "$ULIB32/d3d9.lib"
    ;;
virgltest)
    "$CL" $UFLAGS /O1 /Fo"$OBJ/virgltest.obj" -- "$HERE/virgltest.c"
    "$LINK" /nologo /NODEFAULTLIB /ENTRY:entry /SUBSYSTEM:WINDOWS,6.01 /MACHINE:X64 /OUT:"$OUT/virgltest.exe" \
        "$OBJ/virgltest.obj" "$ULIB/kernel32.Lib" "$ULIB/User32.Lib"
    ;;
ddtest)
    # 32-bit, like most DirectDraw / Direct3D 7 and 8 programs
    "$CL" $UFLAGS32 /O1 /Fo"$OBJ/ddtest.obj" -- "$HERE/ddtest.c"
    "$LINK" /nologo /NODEFAULTLIB /ENTRY:entry /SUBSYSTEM:WINDOWS,6.01 /MACHINE:X86 /SAFESEH:NO /OUT:"$OUT/ddtest.exe" \
        "$OBJ/ddtest.obj" "$ULIB32/kernel32.Lib" "$ULIB32/User32.Lib" "$ULIB32/ddraw.lib" "$ULIB32/dxguid.lib"
    ;;
dxvatest)
    "$CL" $UFLAGS /O1 /Fo"$OBJ/dxvatest.obj" -- "$HERE/dxvatest.c"
    "$LINK" /nologo /NODEFAULTLIB /ENTRY:entry /SUBSYSTEM:WINDOWS,6.01 /MACHINE:X64 /OUT:"$OUT/dxvatest.exe" \
        "$OBJ/dxvatest.obj" "$ULIB/kernel32.Lib" "$ULIB/User32.Lib" "$ULIB/d3d9.lib" "$ULIB/dxva2.lib" "$ULIB/Ole32.Lib"
    ;;
winprobe)
    "$CL" $UFLAGS /O1 /Fo"$OBJ/winprobe.obj" -- "$HERE/winprobe.c"
    "$LINK" /nologo /NODEFAULTLIB /ENTRY:entry /SUBSYSTEM:WINDOWS,6.01 /MACHINE:X64 /OUT:"$OUT/winprobe.exe" \
        "$OBJ/winprobe.obj" "$ULIB/kernel32.Lib" "$ULIB/User32.Lib"
    ;;
*) echo "usage: $0 [viogpu7|viogpuxp|d3d9test|virgltest|ddtest|dxvatest|winprobe]" >&2; exit 1 ;;
esac
rm -rf "$OBJ"
ls -la "$OUT"
