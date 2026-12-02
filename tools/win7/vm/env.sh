# Sourced by the VM scripts: where things live.
#
# This work is licensed under the terms of the BSD 3-Clause License. See the
# LICENSE file in the top-level directory. SPDX-License-Identifier: BSD-3-Clause
#   VIOGPU_WIN7_VM   the VM's state: win7.qcow2, data.img, unattend.iso, QMP
#                    socket, logs, screenshots (default: temp/vm)
#   WIN7_ISO         the Windows 7 x64 install ISO
#                    (default: temp/Windows 7 Ultimate x64.iso)
TOOLS=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$TOOLS/../../.." && pwd)
VM=${VIOGPU_WIN7_VM:-$REPO/temp/vm}
WIN7_ISO=${WIN7_ISO:-$REPO/temp/Windows 7 Ultimate x64.iso}
# The folder on the data disk. The name is fixed in the guest: the unattended
# install registers check.cmd from it at every logon.
PAYLOAD_DIR=viogpuxp-test
VOL=/Volumes/VGTEST
mkdir -p "$VM/shots" "$VM/logs"
