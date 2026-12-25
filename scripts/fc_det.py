"""determinism.py (the main copy's) with the pictures kept: each run's h2classic_tick_*.bmp (H2N_SHOT_TICKS) are made
into small PNGs in launcher/autotest/freecam_shots/<run folder>/ before determinism.py's run() deletes them.
    python fc_det.py <determinism.py's arguments>"""
import os
import struct
import sys
import zlib

MAIN = "G:/RecompProjects/Halo-2-Classic/scripts"
sys.path.insert(0, MAIN)
import autotest  # noqa: E402
import determinism  # noqa: E402

KEEP = os.path.join(autotest.LAUNCHER, "autotest", "freecam_shots")


def bmp_to_png(src, dst, step=3):
    with open(src, "rb") as f:
        data = f.read()
    off, = struct.unpack_from("<I", data, 10)
    w, h, _, bpp = struct.unpack_from("<iiHH", data, 18)
    flip = h > 0
    h = abs(h)
    bpr = (w * bpp // 8 + 3) & ~3
    px = bpp // 8
    rows = []
    for y in range(0, h, step):
        sy = h - 1 - y if flip else y
        base = off + sy * bpr
        row = bytearray(b"\x00")
        for x in range(0, w, step):
            b, g, r = data[base + x * px: base + x * px + 3]
            row += bytes((r, g, b))
        rows.append(bytes(row))
    ow, oh = (w + step - 1) // step, len(rows)

    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", ow, oh, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(b"".join(rows), 6)) + chunk(b"IEND", b"")
    with open(dst, "wb") as f:
        f.write(png)


_run_once = autotest.run_once


def run_once(exe, out_dir, extra, args):
    took = _run_once(exe, out_dir, extra, args)
    shots = sorted(f for f in os.listdir(out_dir) if f.startswith("h2classic_tick_") and f.endswith(".bmp"))
    if shots:
        keep = os.path.join(KEEP, os.path.basename(os.path.dirname(out_dir)), os.path.basename(out_dir))
        os.makedirs(keep, exist_ok=True)
        for f in shots:
            try:
                bmp_to_png(os.path.join(out_dir, f), os.path.join(keep, f[:-4] + ".png"))
            except Exception as e:  # noqa: BLE001
                print("  picture %s: %s" % (f, e))
        print("  %d pictures kept in %s" % (len(shots), keep))
    return took


autotest.run_once = run_once
if __name__ == "__main__":
    determinism.main()
