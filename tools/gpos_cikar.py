#!/usr/bin/env python3
"""src/yazi/nar_*.c TTF dizilerinden GPOS/GSUB/GDEF/BASE tablolarını çıkarır (2026-12-23).

Neden: LVGL 9.2.2 TinyTTF (stb_truetype_htcw) bu alt küme yazı tipinin GPOS tablosunu okurken dizinin dışına
taşıyor; kerning kapalıyken bile okuyor (lv_tiny_ttf.c:466). Pulsar'da bu adres eşlenmemiş → "Cache error".
Tablolar çıkınca stbtt kerning aramaz. Harf şekilleri ve ölçüleri değişmez. Bağımlılık yok (fontTools gerekmez).
Kullanım: python3 tools/gpos_cikar.py src/yazi/nar_medium.c src/yazi/nar_semibold.c
"""
import re, struct, sys

AT = {b"GPOS", b"GSUB", b"GDEF", b"BASE", b"JSTF"}

def ttf_temizle(veri: bytes) -> bytes:
    surum, n = struct.unpack(">IH", veri[:6])
    kayit = [struct.unpack(">4sIII", veri[12 + 16 * i: 28 + 16 * i]) for i in range(n)]
    kal = [k for k in kayit if k[0] not in AT]
    m = len(kal)
    es = 1 << (m.bit_length() - 1)
    bas = struct.pack(">IHHHH", surum, m, es * 16, es.bit_length() - 1, m * 16 - es * 16)
    ofs = 12 + 16 * m
    dizin, govde = b"", b""
    for etiket, sag, o, uz in sorted(kal, key=lambda k: k[0]):
        t = veri[o:o + uz]
        dizin += struct.pack(">4sIII", etiket, sag, ofs + len(govde), uz)
        govde += t + b"\0" * ((4 - uz % 4) % 4)
    print("  çıkan:", sorted(k[0].decode() for k in kayit if k[0] in AT), "| kalan", m, "tablo")
    return bas + dizin + govde

for yol in sys.argv[1:]:
    s = open(yol, encoding="utf-8").read()
    ad = re.search(r"const uint8_t (\w+)\[(\d+)\] = \{", s)
    sayilar = re.search(r"= \{(.*?)\};", s, re.S).group(1)
    veri = bytes(int(x) for x in sayilar.replace("\n", "").split(",") if x.strip())
    assert len(veri) == int(ad.group(2)), (len(veri), ad.group(2))
    yeni = ttf_temizle(veri)
    satirlar = ",\n".join(",".join(str(b) for b in yeni[i:i + 32]) for i in range(0, len(yeni), 32))
    bas_yorum = s[:s.index("#include")]
    cikti = (bas_yorum.rstrip().removesuffix("*/") + "GPOS/GSUB/GDEF çıkarıldı (tools/gpos_cikar.py). */\n"
             "#include <stdint.h>\n#include <stddef.h>\n#if defined(NAR_TTF_FONTS) && NAR_TTF_FONTS\n"
             f"const uint8_t {ad.group(1)}[{len(yeni)}] = {{\n{satirlar},\n}};\n"
             f"const size_t {ad.group(1)}_size = {len(yeni)};\n#endif\n")
    open(yol, "w", encoding="utf-8").write(cikti)
    print(yol, len(veri), "->", len(yeni), "bayt")
