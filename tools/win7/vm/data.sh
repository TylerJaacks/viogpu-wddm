#!/bin/sh
# data.sh create|mount|unmount|sync -- the FAT32 disk (data.img) that carries
# the test scripts and driver package into the guest and the logs back out.
# Never mount it while the VM is running. PKG=dir picks the package to stage.
#
# This work is licensed under the terms of the BSD 3-Clause License. See the
# LICENSE file in the top-level directory. SPDX-License-Identifier: BSD-3-Clause
set -eu
. "$(dirname "$0")/env.sh"
IMG="$VM/data.img"
D="$VOL/$PAYLOAD_DIR"
attach() { hdiutil attach -imagekey diskimage-class=CRawDiskImage -nomount "$IMG" | awk 'NR==1{print $1}'; }
case "${1:-}" in
create)
    rm -f "$IMG"; mkfile -n 256m "$IMG"
    dev=$(attach); diskutil eraseDisk FAT32 VGTEST MBRFormat "$dev" >/dev/null
    "$0" _copy; diskutil eject "$dev" >/dev/null; echo "created $IMG" ;;
mount)
    dev=$(attach); diskutil mount "${dev}s1" >/dev/null; echo "$VOL" ;;
unmount)
    diskutil eject VGTEST >/dev/null 2>&1 || true ;;
sync)   # refresh the scripts and driver package, keep the logs
    dev=$(attach); diskutil mount "${dev}s1" >/dev/null; "$0" _copy; diskutil eject "$dev" >/dev/null; echo synced ;;
_copy)
    mkdir -p "$D/logs"
    cp "$TOOLS"/payload/*.cmd "$TOOLS"/payload/*.ps1 "$REPO/build/VirtIOTestCert.cer" "$D/"
    for t in d3d9test/d3d9test d3d9test/d3d9test32 virgltest/virgltest ddtest/ddtest dxvatest/dxvatest winprobe/winprobe; do
        T="$REPO/temp/out/$t.exe"
        if [ -f "$T" ]; then cp "$T" "$D/"; else echo "note: $T not built (build-clang.sh ${t%%/*})" >&2; fi
    done
    rm -rf "$D/pkg"; mkdir -p "$D/pkg"
    if [ -n "${PKG:-}" ]; then
        cp "$PKG"/*.inf "$PKG"/*.sys "$D/pkg/"
        cp "$PKG"/*.dll "$PKG"/*.cat "$D/pkg/" 2>/dev/null || true
    fi
    dot_clean -m "$VOL" 2>/dev/null || true; find "$VOL" -name '._*' -delete 2>/dev/null || true ;;
*) echo "usage: $0 create|mount|unmount|sync" >&2; exit 1 ;;
esac
