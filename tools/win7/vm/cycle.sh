#!/bin/sh
# cycle.sh PKGDIR [TAG] -- one test cycle of a driver package in the VM:
# revert the disk to the baseline snapshot, test-sign the package, stage it on
# the data disk, boot, accept the unsigned-driver prompt, reboot into the
# driver, let check.cmd record the results, then print a summary.
#
# Logs land in $VM/logs/TAG, screenshots in $VM/shots/TAG-*.png.
#   SNAP=name      snapshot to revert to first (default wddm-stage1; none = keep)
#   SHOTS=n        screenshots, 20 s apart, after the driver is up (default 24)
#   HOLD=1         keep the guest running after check.cmd (for FEATURES)
#   FEATURES=path  a script run against the live guest afterwards (features.sh)
#
# This work is licensed under the terms of the BSD 3-Clause License. See the
# LICENSE file in the top-level directory. SPDX-License-Identifier: BSD-3-Clause
set -eu
. "$(dirname "$0")/env.sh"
PKG=$(cd "${1:?usage: cycle.sh PKGDIR [TAG]}" && pwd)
TAG=${2:-cycle}
if [ -n "${FEATURES:-}" ]; then
    FEATURES=$(cd "$(dirname "$FEATURES")" && pwd)/$(basename "$FEATURES")
    [ -x "$FEATURES" ] || { echo "FEATURES=$FEATURES is not an executable script" >&2; exit 1; }
fi
cd "$VM"
SNAP=${SNAP:-wddm-stage1}
[ "$SNAP" = none ] || qemu-img snapshot -a "$SNAP" win7.qcow2

"$TOOLS/../sign.sh" "$PKG" >/dev/null
"$TOOLS/data.sh" mount >/dev/null 2>&1
L="$VOL/$PAYLOAD_DIR/logs"
# Clear the previous run's results. firstlogon.log and specialize.log stay:
# they come from the install, and check.cmd waits for firstlogon.log.
rm -f "$L"/forceinst.log "$L"/check*.log "$L"/ci*.log "$L"/events*.log "$L"/aero.log \
      "$L"/d3d9test.log "$L"/setupapi.dev.log "$VOL/$PAYLOAD_DIR/hold.txt"
PKG="$PKG" "$TOOLS/data.sh" _copy
[ "${HOLD:-0}" = 1 ] && touch "$VOL/$PAYLOAD_DIR/hold.txt"
"$TOOLS/data.sh" unmount

Q() { python3 "$TOOLS/qmp.py" "$@"; }
W() { python3 -c "import time; time.sleep($1)"; }
: > serial.log; : > debugcon.log
"$TOOLS/run.sh" boot > "qemu-$TAG.log" 2>&1 &
QPID=$!
i=0; until [ -S qmp.sock ] && Q status >/dev/null 2>&1; do i=$((i+1)); [ $i -lt 30 ] || exit 1; sleep 1; done
# Logon (~45 s), then the "install this driver software anyway?" prompt
W 62
Q shot "shots/$TAG-prompt.png" >/dev/null
Q keys tab >/dev/null; Q keys ret >/dev/null
# The reboot into the driver and check.cmd
W 100
Q shot "shots/$TAG-desktop.png" >/dev/null 2>&1 || true
k=0
while kill -0 $QPID 2>/dev/null && [ $k -lt "${SHOTS:-24}" ]; do
    W 20; k=$((k+1)); Q shot "shots/$TAG-t$k.png" >/dev/null 2>&1 || true
done
if [ -n "${FEATURES:-}" ] && kill -0 $QPID 2>/dev/null; then
    "$FEATURES" "$TAG" || echo "features script failed" >&2
    Q keys meta_l-r >/dev/null 2>&1; W 3
    Q type "shutdown -s -t 0" >/dev/null 2>&1; Q keys ret >/dev/null 2>&1
    W 60
fi
kill $QPID 2>/dev/null || true
wait $QPID || true

"$TOOLS/data.sh" mount >/dev/null 2>&1
R() { python3 "$TOOLS/readlog.py" "$1"; }
echo "--- install"; R "$L/forceinst.log" | grep -E "Update|ErrorCode|DriverVersion" || true
echo "--- check";   R "$L/check1.log" | grep -E "ErrorCode|DriverVersion|STATE|^modes|^current|^set |done" || true
echo "--- d3d9";    R "$L/d3d9test.log" | grep -E "GetDeviceCaps\(HAL\)|CreateDevice|readback|pixel" | head -8 || true
echo "--- aero";    R "$L/aero.log" | grep -E "^(before|after|end):" || true
mkdir -p "logs/$TAG"; cp "$L"/* "logs/$TAG/" 2>/dev/null || true
"$TOOLS/data.sh" unmount
