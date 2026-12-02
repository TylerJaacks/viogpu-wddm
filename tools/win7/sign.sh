#!/bin/sh
# sign.sh DIR -- test-signs every .sys and .dll in DIR with the repository's
# test certificate (build/VirtIOTestCert.pfx) using osslsigncode. SHA-1
# digests: Windows 7 without KB3033929 cannot verify SHA-256 signatures.
#
# This work is licensed under the terms of the BSD 3-Clause License. See the
# LICENSE file in the top-level directory. SPDX-License-Identifier: BSD-3-Clause
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
DIR=${1:?usage: sign.sh DIR}
PFX="$HERE/../../build/VirtIOTestCert.pfx"
for f in "$DIR"/*.sys "$DIR"/*.dll; do
    [ -f "$f" ] || continue
    osslsigncode sign -pkcs12 "$PFX" -pass "" -h sha1 -n "viogpu test build" -in "$f" -out "$f.signed" >/dev/null
    mv "$f.signed" "$f"
    echo "signed $(basename "$f")"
done
