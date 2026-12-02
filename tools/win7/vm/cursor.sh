#!/bin/sh
# cursor.sh TAG -- moves the pointer to known places on a running desktop
# (corners, the middle, a text field for the I-beam) through QMP, for
# checking the hardware cursor: a debug build logs each shape and position
# to the debug console, to compare with the coordinates sent here. A
# hardware cursor is drawn by the host's display, not into the guest
# framebuffer, so guest screenshots never show it; with HOSTSHOT=1 a host
# screenshot (screencapture) is taken too. Run it through cycle-utm.sh:
#   FEATURES=tools/win7/vm/cursor.sh tools/win7/vm/cycle-utm.sh PKG TAG
#
# This work is licensed under the terms of the BSD 3-Clause License. See the
# LICENSE file in the top-level directory. SPDX-License-Identifier: BSD-3-Clause
set -u
. "$(dirname "$0")/env.sh"
cd "$VM"
TAG=${1:-cursor}
mkdir -p shots
Q() { python3 "$TOOLS/qmp.py" "$@" >/dev/null 2>&1; }
W() { python3 -c "import time; time.sleep($1)"; }
N=0
S() {
    N=$((N + 1))
    Q shot "$(printf "shots/%s-%02d-%s.png" "$TAG" "$N" "$1")"
    [ "${HOSTSHOT:-0}" = 1 ] && screencapture -x "$(printf "shots/%s-%02d-%s-host.png" "$TAG" "$N" "$1")" 2>/dev/null
    echo "$(date +%s) $N $1" >> "shots/$TAG-steps.txt"
}
: > "shots/$TAG-steps.txt"
AT() { Q move "$1" "$2"; W 3; S "$3"; }

AT 100 100 at-100-100
AT 512 384 at-512-384
AT 0 0 at-0-0
AT 1023 767 at-1023-767
AT 1000 20 at-1000-20
# Notepad's edit area: the text I-beam (a monochrome shape with a hotspot)
Q keys meta_l-r; W 10; Q type notepad; Q keys ret; W 20
AT 300 300 notepad-ibeam
AT 302 302 notepad-ibeam-2
# the title bar: back to the arrow
Q keys meta_l-up; W 5
AT 300 8 title-arrow
Q keys alt-f4; W 3; Q keys tab; Q keys ret; W 3
AT 512 384 end
