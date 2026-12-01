# Capture the nested KWin workspace to a PNG. Runs inside the box only.
# usage: python3 -I tests/shot.py out.png
import os, sys, threading
import dbus
from PIL import Image

def main(path):
    bus = dbus.SessionBus()
    obj = bus.get_object("org.kde.KWin", "/org/kde/KWin/ScreenShot2")
    iface = dbus.Interface(obj, "org.kde.KWin.ScreenShot2")
    r, w = os.pipe()
    chunks = []
    def reader():
        while True:
            b = os.read(r, 1 << 20)
            if not b:
                break
            chunks.append(b)
    t = threading.Thread(target=reader); t.start()
    meta = iface.CaptureWorkspace({"native-resolution": True}, dbus.types.UnixFd(w))
    os.close(w); t.join(); os.close(r)
    data = b"".join(chunks)
    wd, ht, st = int(meta["width"]), int(meta["height"]), int(meta["stride"])
    # QImage formats: 4/5/6 are 0xAARRGGBB words (BGRA bytes on little endian),
    # 16/17/18 are RGBX/RGBA8888 byte order
    fmt = int(meta.get("format", 5))
    raw = "RGBA" if fmt in (16, 17, 18) else "BGRA"
    img = Image.frombuffer("RGBA", (wd, ht), data, "raw", raw, st, 1)
    img.convert("RGB").save(path)
    print("shot", path, wd, ht, "fmt", fmt)

main(sys.argv[1])
