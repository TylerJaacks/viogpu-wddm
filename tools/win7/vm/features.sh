#!/bin/sh
# features.sh TAG -- exercises the Aero features on a running, composited
# desktop through QMP input, with a screenshot after each step
# ($VM/shots/TAG-NN-name.png). Run it through cycle.sh:
#   HOLD=1 SHOTS=13 FEATURES=tools/win7/vm/features.sh tools/win7/vm/cycle.sh PKG TAG
#
# The guest renders in software under TCG and lags the input by seconds, so
# every step settles before its screenshot. Aero Shake needs a fast
# back-and-forth drag: qmp.py shake sends it from one connection; it shows
# on a host-rendered guest (UTM, virgl) only, as a software-rendered one
# polls the mouse too slowly.
#
# This work is licensed under the terms of the BSD 3-Clause License. See the
# LICENSE file in the top-level directory. SPDX-License-Identifier: BSD-3-Clause
set -u
. "$(dirname "$0")/env.sh"
cd "$VM"
TAG=${1:-feat}
Q() { python3 "$TOOLS/qmp.py" "$@" >/dev/null 2>&1; }
W() { python3 -c "import time; time.sleep($1)"; }
N=0
S() { N=$((N + 1)); f=$(printf "shots/%s-%02d-%s.png" "$TAG" "$N" "$1"); Q shot "$f"; echo "$f"; }
# DRAG X1 Y1 X2 Y2: drag in 20 steps and dwell before releasing (edge snap needs it)
DRAG() { Q move "$1" "$2"; W 1; Q down; W 1
         i=1; while [ $i -le 20 ]; do
             Q move "$(python3 -c "print($1+($3-$1)*$i/20)")" "$(python3 -c "print($2+($4-$2)*$i/20)")"; W 0.1; i=$((i+1)); done
         W 4; Q up; }
NOTEPAD() { Q keys meta_l-r; W 10; Q type notepad; Q keys ret; W 25; Q type "$1"; W 5; }

NOTEPAD "Aero Snap test"
S start

# Snap from the keyboard
Q keys meta_l-left;  W 15; S snap-left
Q keys meta_l-right; W 15; S snap-left-undone
Q keys meta_l-right; W 15; S snap-right
Q keys meta_l-up;    W 15; S maximized
Q keys meta_l-down;  W 15; S restored

# Snap by dragging the title bar of a maximized window to the left edge, then to the top
Q keys meta_l-up; W 15
DRAG 512 10 0 400;   W 15; S drag-snap-left
DRAG 256 10 512 0;   W 15; S drag-top-maximize

# A second window, snapped right
NOTEPAD "Second window"
Q keys meta_l-left; W 15; Q keys meta_l-right; W 15; Q keys meta_l-right; W 15
S two-windows

# Aero Peek: hover over Show desktop, then Win+Space
Q move 1023 767; W 20; S peek-hover
Q move 600 400; W 15
Q kdown meta_l; W 0.5; Q kdown spc; W 20; S peek-winspace
Q kup spc; W 0.3; Q kup meta_l; W 15

# Alt+Tab with live thumbnails
Q kdown alt; W 0.5; Q keys tab; W 20; S alttab
Q kup alt; W 15

# Flip 3D
Q kdown meta_l; W 0.5; Q keys tab; W 25; S flip3d
Q keys tab; W 20; S flip3d-next
Q kup meta_l; W 20

# Aero Shake: shake the active window's title bar; the other window minimizes,
# shaking again brings it back
Q keys meta_l-up; W 10
Q shake 512 10 70 8 0.25; W 10; S shake-minimized-others
# Restoring is less reliable from synthetic input: a second shake like the
# first is usually not taken for one, a third, wider one has restored them
# (winprobe.log shows whether the windows came back)
Q shake 512 10 70 8 0.25; W 10; S shake-restored-others
Q shake 512 10 110 14 0.3; W 10; S shake-restored-others-2
Q keys meta_l-down; W 10

# Taskbar thumbnails
for x in 275 335 395 455; do Q move $x 748; W 15; S "taskbar-$x"; done
Q move 600 400; W 5; S end
