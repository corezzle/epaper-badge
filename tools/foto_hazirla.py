#!/usr/bin/env python3
"""Fotoğrafı yaka kartı biçimine çevirir (2026-12-23): kırp → 224x280 → gri → Floyd-Steinberg 4 ton → 2 bit/piksel.
Kurulum sayfasındaki (src/sayfa.html) dönüşümle aynı. Bağımlılık yok: kırpma/ölçek macOS `sips` ile.
Kullanım: python3 -I tools/foto_hazirla.py <resim> <çıktı.bin> [kırp_y kırp_x kırp_yük kırp_gen] [kontrast=1.15] [parlak=0]
Çıktı: .bin (15 680 bayt) ve yanında önizleme .png"""
import struct, subprocess, sys, os, tempfile
W, H = 224, 280
gir, cik = sys.argv[1], sys.argv[2]
kirp = list(map(int, sys.argv[3:7])) if len(sys.argv) >= 7 else None
k = float(sys.argv[7]) if len(sys.argv) > 7 else 1.15
b = float(sys.argv[8]) if len(sys.argv) > 8 else 0.0
tmp = tempfile.mkdtemp()
bmp = os.path.join(tmp, "a.bmp")
subprocess.run(["sips", "-s", "format", "bmp", gir, "--out", bmp], check=True, capture_output=True)
d = open(bmp, "rb").read()
ofs = struct.unpack("<I", d[10:14])[0]
gen, yuk = struct.unpack("<ii", d[18:26]); bpp = struct.unpack("<H", d[28:30])[0]
adim = (gen * bpp // 8 + 3) & ~3
def lum(x, y):
    sy = abs(yuk) - 1 - y if yuk > 0 else y
    p = ofs + sy * adim + x * (bpp // 8)
    return .299 * d[p + 2] + .587 * d[p + 1] + .114 * d[p]
ky, kx, kh, kw = kirp if kirp else (0, 0, abs(yuk), gen)
g = [0.0] * (W * H)
for y in range(H):                      # alan ortalamasıyla küçült
    y0, y1 = ky + y * kh // H, max(ky + (y + 1) * kh // H, ky + y * kh // H + 1)
    for x in range(W):
        x0, x1 = kx + x * kw // W, max(kx + (x + 1) * kw // W, kx + x * kw // W + 1)
        t = sum(lum(xx, yy) for yy in range(y0, y1) for xx in range(x0, x1)) / ((y1 - y0) * (x1 - x0))
        g[y * W + x] = (t - 128) * k + 128 + b
out = bytearray(W * H // 4); onz = bytearray(W * H)
for y in range(H):
    for x in range(W):
        i = y * W + x; v = max(0.0, min(255.0, g[i])); q = int(round(v / 85)); e = v - q * 85
        if x + 1 < W: g[i + 1] += e * 7 / 16
        if y + 1 < H:
            if x > 0: g[i + W - 1] += e * 3 / 16
            g[i + W] += e * 5 / 16
            if x + 1 < W: g[i + W + 1] += e / 16
        out[i >> 2] |= q << (6 - 2 * (i & 3)); onz[i] = q * 85
open(cik, "wb").write(out)
pgm = os.path.join(tmp, "o.pgm"); open(pgm, "wb").write(b"P5 %d %d 255\n" % (W, H) + bytes(onz))
png = os.path.splitext(cik)[0] + "_onizleme.png"
subprocess.run(["sips", "-s", "format", "png", pgm, "--out", png], capture_output=True)
print(cik, len(out), "bayt;", png if os.path.exists(png) else "(önizleme yok)")
