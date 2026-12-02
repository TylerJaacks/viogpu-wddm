"""Drives the test VM through QMP.

qmp.py shot FILE.png | keys KEY... | type TEXT | quit | status
       | move X Y | click X Y | down [BTN] | up [BTN] | drag X1 Y1 X2 Y2 [STEPS]
       | kdown KEY | kup KEY | rel DX DY | shake X Y [AMPLITUDE] [SWINGS] [PERIOD]

Keys are QEMU qcodes, joined with '-' for chords (meta_l-r, alt-tab).
Coordinates are for a 1024x768 desktop (SCREEN_W/SCREEN_H override).
The socket is $QMP_SOCK (a path, or tcp:HOST:PORT), else $VIOGPU_WIN7_VM/qmp.sock (default temp/vm).

SPDX-License-Identifier: BSD-3-Clause"""
import json, os, socket, sys, time
here = os.path.dirname(os.path.abspath(__file__))
vm = os.environ.get("VIOGPU_WIN7_VM") or os.path.join(here, "..", "..", "..", "temp", "vm")
addr = os.environ.get("QMP_SOCK") or os.path.join(vm, "qmp.sock")
if addr.startswith("tcp:"):   # tcp:HOST:PORT, for a sandboxed QEMU (UTM)
    host, port = addr[4:].rsplit(":", 1)
    s = socket.create_connection((host, int(port)))
else:
    s = socket.socket(socket.AF_UNIX); s.connect(addr)
f = s.makefile("rw")
def rd():
    while True:
        m = json.loads(f.readline())
        if "event" not in m: return m
def cmd(c, **a):
    f.write(json.dumps({"execute": c, "arguments": a} if a else {"execute": c}) + "\n"); f.flush(); return rd()
f.readline(); cmd("qmp_capabilities")
op = sys.argv[1]
def ppm_to_png(src, dst):
    import struct, zlib
    data = open(src, "rb").read()
    parts = data.split(maxsplit=4)        # P6 W H MAX pixels
    w, h = int(parts[1]), int(parts[2]); px = parts[4]
    raw = b"".join(b"\0" + px[y * w * 3:(y + 1) * w * 3] for y in range(h))
    chunk = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    open(dst, "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                          + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))
if op == "shot":
    # QMP_SHOT_DIR: a directory a sandboxed QEMU (UTM) may write, for a PPM
    # dump that is converted here (UTM's QEMU has no PNG support).
    if os.environ.get("QMP_SHOT_DIR"):
        tmp = os.path.join(os.environ["QMP_SHOT_DIR"], "qmp-shot.ppm")
        r = cmd("screendump", filename=tmp)
        if "error" not in r:
            ppm_to_png(tmp, os.path.abspath(sys.argv[2])); os.remove(tmp)
        print(r)
    else:
        print(cmd("screendump", filename=os.path.abspath(sys.argv[2]), format="png"))
elif op == "keys":   # e.g. keys alt-i ret tab
    for k in sys.argv[2:]:
        cmd("send-key", keys=[{"type": "qcode", "data": p} for p in k.split("-")]); time.sleep(0.3)
elif op == "type":
    for ch in sys.argv[2]:
        k = {" ": "spc", "\n": "ret", "\\": "backslash", ":": "shift-semicolon", ".": "dot", "-": "minus"}.get(ch, ch.lower())
        if ch.isupper(): k = "shift-" + k
        cmd("send-key", keys=[{"type": "qcode", "data": p} for p in k.split("-")]); time.sleep(0.08)
elif op == "rel":   # relative motion (PS/2 mouse): deltas queue instead of coalescing
    cmd("input-send-event", events=[{"type": "rel", "data": {"axis": "x", "value": int(sys.argv[2])}},
                                    {"type": "rel", "data": {"axis": "y", "value": int(sys.argv[3])}}])
elif op in ("move", "click", "down", "up", "drag", "kdown", "kup", "shake"):
    W, H = int(os.environ.get("SCREEN_W", 1024)), int(os.environ.get("SCREEN_H", 768))
    def mv(x, y):
        cmd("input-send-event", events=[{"type": "abs", "data": {"axis": "x", "value": int(x * 32767 / (W - 1))}},
                                        {"type": "abs", "data": {"axis": "y", "value": int(y * 32767 / (H - 1))}}])
    def btn(down, b="left"):
        cmd("input-send-event", events=[{"type": "btn", "data": {"down": down, "button": b}}])
    a = sys.argv[2:]
    if op == "move": mv(float(a[0]), float(a[1]))
    elif op == "click": mv(float(a[0]), float(a[1])); time.sleep(0.1); btn(True); time.sleep(0.1); btn(False)
    elif op == "down": btn(True, a[0] if a else "left")
    elif op == "up": btn(False, a[0] if a else "left")
    elif op == "drag":
        x1, y1, x2, y2 = map(float, a[:4]); n = int(a[4]) if len(a) > 4 else 20
        mv(x1, y1); time.sleep(0.2); btn(True); time.sleep(0.2)
        for i in range(1, n + 1):
            mv(x1 + (x2 - x1) * i / n, y1 + (y2 - y1) * i / n); time.sleep(0.05)
        time.sleep(0.3); btn(False)
    elif op == "shake":
        # Aero Shake: grab the title bar at X Y and swing left and right
        # quickly, every move on this one connection (no per-move startup).
        x, y = float(a[0]), float(a[1])
        amp = float(a[2]) if len(a) > 2 else 60; swings = int(a[3]) if len(a) > 3 else 6
        period = float(a[4]) if len(a) > 4 else 0.24
        mv(x, y); time.sleep(0.3); btn(True); time.sleep(0.3)
        steps = 6
        for k in range(swings):
            side = amp if k % 2 == 0 else -amp
            for i in range(1, steps + 1):
                mv(x + side * i / steps, y); time.sleep(period / 2 / steps)
            for i in range(steps - 1, -1, -1):
                mv(x + side * i / steps, y); time.sleep(period / 2 / steps)
        time.sleep(0.3); btn(False)
    elif op in ("kdown", "kup"):
        cmd("input-send-event", events=[{"type": "key", "data": {"down": op == "kdown", "key": {"type": "qcode", "data": a[0]}}}])
elif op == "quit":
    print(cmd("quit"))
elif op == "status":
    print(cmd("query-status"))
