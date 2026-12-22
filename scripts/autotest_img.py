"""Image helpers for scripts/autotest.py - no third-party packages.

read_bmp(path)            -> (width, height, rgb bytes, top row first)
write_png(path, w, h, rgb) writes an 8-bit RGB PNG
scale_down(w, h, rgb, k)   -> every k-th pixel (a quick preview)
compare(a, b)              -> dict of difference statistics, plus a diff picture (differing pixels in red over a dimmed copy)
"""
import struct
import zlib


def read_bmp(path):
    with open(path, 'rb') as f:
        data = f.read()
    if data[:2] != b'BM':
        raise ValueError(path + ': not a BMP')
    offset = struct.unpack_from('<I', data, 10)[0]
    width, height = struct.unpack_from('<ii', data, 18)
    bits = struct.unpack_from('<H', data, 28)[0]
    if bits not in (24, 32):
        raise ValueError(path + ': %d-bit BMP not handled' % bits)
    bottom_up = height > 0
    height = abs(height)
    step = bits // 8
    stride = (width * step + 3) & ~3
    out = bytearray(width * height * 3)
    for y in range(height):
        src_row = (height - 1 - y) if bottom_up else y
        row = data[offset + src_row * stride: offset + src_row * stride + width * step]
        o = y * width * 3
        # BMP rows are BGR(A): to RGB
        out[o:o + width * 3:3] = row[2::step][:width]
        out[o + 1:o + width * 3:3] = row[1::step][:width]
        out[o + 2:o + width * 3:3] = row[0::step][:width]
    return width, height, bytes(out)


def write_png(path, width, height, rgb):
    raw = bytearray()
    for y in range(height):
        raw.append(0)
        raw += rgb[y * width * 3:(y + 1) * width * 3]

    def chunk(tag, body):
        return struct.pack('>I', len(body)) + tag + body + struct.pack('>I', zlib.crc32(tag + body) & 0xffffffff)
    png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0))
    png += chunk(b'IDAT', zlib.compress(bytes(raw), 6)) + chunk(b'IEND', b'')
    with open(path, 'wb') as f:
        f.write(png)


def scale_down(width, height, rgb, k):
    w, h = width // k, height // k
    out = bytearray(w * h * 3)
    for y in range(h):
        row = rgb[(y * k) * width * 3:(y * k + 1) * width * 3]
        o = y * w * 3
        for c in range(3):
            out[o + c:o + w * 3:3] = row[c::3 * k][:w]
    return w, h, bytes(out)


def compare(a, b, threshold=8):
    """a, b: (w, h, rgb). Pixels whose largest channel difference is above threshold count as different."""
    (wa, ha, pa), (wb, hb, pb) = a, b
    if (wa, ha) != (wb, hb):
        return {'same_size': False, 'size_a': (wa, ha), 'size_b': (wb, hb)}
    n = wa * ha
    if pa == pb:
        return {'same_size': True, 'pixels': n, 'differing': 0, 'differing_pct': 0.0, 'largest': 0, 'mean': 0.0,
                'identical': True, 'diff': None}
    diff = bytearray(n * 3)
    differing = 0
    largest = 0
    total = 0
    # channel differences in bulk (bytes -> ints per channel)
    for i in range(n):
        o = i * 3
        d = max(abs(pa[o] - pb[o]), abs(pa[o + 1] - pb[o + 1]), abs(pa[o + 2] - pb[o + 2]))
        total += d
        if d > largest:
            largest = d
        if d > threshold:
            differing += 1
            diff[o] = 255
        else:
            g = (pa[o] + pa[o + 1] + pa[o + 2]) // 9
            diff[o] = diff[o + 1] = diff[o + 2] = g
    return {'same_size': True, 'pixels': n, 'differing': differing, 'differing_pct': 100.0 * differing / n,
            'largest': largest, 'mean': total / n, 'identical': pa == pb, 'diff': (wa, ha, bytes(diff))}


def contact_sheet(paths, out, k=4, cols=5):
    """Tile BMP screenshots (scaled down by k) into one PNG, in order."""
    tiles = []
    for p in paths:
        w, h, rgb = read_bmp(p)
        tiles.append(scale_down(w, h, rgb, k))
    if not tiles:
        return
    tw, th = tiles[0][0], tiles[0][1]
    rows = (len(tiles) + cols - 1) // cols
    W, H = tw * cols, th * rows
    img = bytearray(W * H * 3)
    for i, (w, h, rgb) in enumerate(tiles):
        ox, oy = (i % cols) * tw, (i // cols) * th
        for y in range(min(h, th)):
            row = rgb[y * w * 3:(y * w + min(w, tw)) * 3]
            at = ((oy + y) * W + ox) * 3
            img[at:at + len(row)] = row
    write_png(out, W, H, bytes(img))
