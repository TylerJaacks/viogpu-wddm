"""Prints a guest log that mixes ANSI (cmd) and UTF-16LE (wmic, reg) runs.

SPDX-License-Identifier: BSD-3-Clause"""
import re, sys
b = open(sys.argv[1], "rb").read()
out, i = [], 0
while i < len(b):
    if b[i:i+2] == b"\xff\xfe" or (i + 3 < len(b) and b[i+1] == 0 and b[i+3] == 0 and b[i] != 0):
        j = i + (2 if b[i:i+2] == b"\xff\xfe" else 0)
        k = j
        while k + 1 < len(b) and b[k+1] == 0 and b[k] != 0:
            k += 2
        out.append(b[j:k].decode("utf-16-le", "replace")); i = k
    else:
        out.append(chr(b[i])); i += 1
t = "".join(out).replace("\r", "").replace("\x00", "")
print(re.sub(r"\n\s*\n+", "\n", t))
