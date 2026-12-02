#!/bin/sh
# cycle-utm.sh PKGDIR [TAG] -- cycle.sh for a UTM VM, which can run QEMU's
# virtio-vga-gl (virgl through ANGLE) where Homebrew's QEMU cannot. The VM is
# a UTM bundle whose Data directory holds win7.qcow2 and data.img; its extra
# QEMU arguments put QMP on tcp:127.0.0.1:4445 and the debug console on
# tcp:127.0.0.1:4446 (see tools/win7/README.md).
#   UTM_VM=name   the UTM VM (default viogpu7-gl)
#   WAIT=s        seconds to let check.cmd run after the reboot (default 420)
#   FEATURES=path a script run against the guest after WAIT (features.sh)
#   REPLACE=0     install through setup (UpdateDriverForPlugAndPlayDevices)
#                 instead of swapping the files of the driver installed in
#                 the snapshot, which needs no prompt (default 1)
#
# This work is licensed under the terms of the BSD 3-Clause License. See the
# LICENSE file in the top-level directory. SPDX-License-Identifier: BSD-3-Clause
set -eu
UTM_VM=${UTM_VM:-viogpu7-gl}
export VIOGPU_WIN7_VM=${VIOGPU_WIN7_VM:-$HOME/Library/Containers/com.utmapp.UTM/Data/Documents/$UTM_VM.utm/Data}
export QMP_SOCK=${QMP_SOCK:-tcp:127.0.0.1:4445}
UTMCTL=/Applications/UTM.app/Contents/MacOS/utmctl
. "$(dirname "$0")/env.sh"
PKG=$(cd "${1:?usage: cycle-utm.sh PKGDIR [TAG]}" && pwd)
TAG=${2:-utm}
if [ -n "${FEATURES:-}" ]; then
    FEATURES=$(cd "$(dirname "$FEATURES")" && pwd)/$(basename "$FEATURES")
fi
cd "$VM"
$UTMCTL stop "$UTM_VM" >/dev/null 2>&1 || true
SNAP=${SNAP:-wddm-stage1}
[ "$SNAP" = none ] || qemu-img snapshot -a "$SNAP" win7.qcow2

"$TOOLS/../sign.sh" "$PKG" >/dev/null
"$TOOLS/data.sh" mount >/dev/null 2>&1
L="$VOL/$PAYLOAD_DIR/logs"
rm -f "$L"/forceinst.log "$L"/check*.log "$L"/ci*.log "$L"/events*.log "$L"/aero.log \
      "$L"/d3d9test.log "$L"/d3d9test32.log "$L"/virgltest.log "$L"/ddtest.log "$L"/dxvatest.log \
      "$L"/winprobe.log "$L"/setupapi.dev.log
PKG="$PKG" "$TOOLS/data.sh" _copy
touch "$VOL/$PAYLOAD_DIR/hold.txt"   # stopped from here instead
rm -f "$VOL/$PAYLOAD_DIR/replace.on"
[ "${REPLACE:-1}" = 1 ] && touch "$VOL/$PAYLOAD_DIR/replace.on"
"$TOOLS/data.sh" unmount

Q() { python3 "$TOOLS/qmp.py" "$@"; }
W() { python3 -c "import time; time.sleep($1)"; }
$UTMCTL start "$UTM_VM"
W 2
nc 127.0.0.1 4446 > debugcon.log 2>/dev/null &
NC=$!
# Accept the unsigned-driver prompt. Boot time varies, so try a few times
# (a stray Tab+Enter on the desktop at worst opens a window).
if [ "${REPLACE:-1}" = 1 ]; then
    W 60
else
    for t in 60 20 20; do W $t; Q keys tab >/dev/null; Q keys ret >/dev/null; done
fi
W "${WAIT:-420}"
if [ -n "${FEATURES:-}" ]; then "$FEATURES" "$TAG" >/dev/null || echo "features script failed" >&2; fi
$UTMCTL stop "$UTM_VM" >/dev/null 2>&1 || true
W 5
kill $NC 2>/dev/null || true

"$TOOLS/data.sh" mount >/dev/null 2>&1
R() { python3 "$TOOLS/readlog.py" "$1"; }
echo "--- install";   R "$L/forceinst.log" | grep -E "Update|ErrorCode|DriverVersion|copied|replaced" || true
echo "--- virgltest"; R "$L/virgltest.log" || true
echo "--- d3d9";      R "$L/d3d9test.log" | grep -E "GetDeviceCaps\(HAL\)|CreateDevice|pixel\(" | head -6 || true
echo "--- aero";      R "$L/aero.log" | grep -E "^(before|end):" || true
mkdir -p "logs/$TAG"; cp "$L"/* "logs/$TAG/" 2>/dev/null || true
"$TOOLS/data.sh" unmount
