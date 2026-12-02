#!/bin/sh
# run.sh install|boot -- start the Windows 7 VM (emulated x86_64, TCG) with
# a virtio-vga adapter, the data disk, QMP and the 0xE9 debug console.
#   install   boot the Windows ISO and unattend.iso (make_unattend.py) once
#   boot      boot the installed disk (default)
#
# This work is licensed under the terms of the BSD 3-Clause License. See the
# LICENSE file in the top-level directory. SPDX-License-Identifier: BSD-3-Clause
set -eu
. "$(dirname "$0")/env.sh"
cd "$VM"
if hdiutil info | grep -q "$VM/data.img"; then
    echo "data.img is attached on the host; run data.sh unmount first" >&2; exit 1
fi
[ -f win7.qcow2 ] || qemu-img create -f qcow2 win7.qcow2 40G >/dev/null

if [ "${1:-boot}" = install ]; then
    set -- \
        -drive "file=$WIN7_ISO,if=ide,index=2,media=cdrom,readonly=on" \
        -drive "file=unattend.iso,if=ide,index=3,media=cdrom,readonly=on" \
        -boot once=d
else
    set --
fi

rm -f qmp.sock
exec qemu-system-x86_64 \
    -name win7-viogpu \
    -machine pc -accel tcg,thread=multi,tb-size=1024 \
    -cpu Westmere -smp 4 -m 3072 \
    -rtc base=utc \
    -drive file=win7.qcow2,if=ide,index=0,media=disk,cache=writeback \
    -drive file=data.img,if=ide,index=1,media=disk,format=raw \
    "$@" \
    -vga none -device virtio-vga \
    -usb -device usb-tablet \
    -nic none \
    -display none \
    -qmp unix:qmp.sock,server=on,wait=off \
    -serial file:serial.log \
    -debugcon file:debugcon.log -global isa-debugcon.iobase=0xe9
