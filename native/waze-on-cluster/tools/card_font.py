#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes the turn card's fonts as antialiased glyph pictures (card_font.h),
drawn once so the tool needs no font file or rasteriser on the car.

    python3 tools/card_font.py Roboto-Bold.ttf Roboto-Regular.ttf > src/card_font_data.cpp
    python3 tools/card_font.py packs <font folder> fonts

src/card_font_data.cpp has the two fonts built into the program, from Roboto
(Apache License 2.0, LICENSES/Apache-2.0.txt): the distance's has ASCII and
the ellipsis; the road's adds Latin-1, Latin Extended-A (the letters of
European road names), Greek, Cyrillic, dashes and quotes; other accented
Latin letters fold to their base letter (card_fold). Roboto 2.137 (2017)
made the committed file.

`packs` writes the road font's other scripts, one file each (fonts/card-<tag>
.font, card_pack.h), from the Noto fonts in the folder (SIL Open Font
License 1.1, LICENSES/OFL-1.1.txt): Noto Sans CJK 2.004
(NotoSansCJK-Regular.ttc, each pack from its region's face), Noto Sans
Hebrew 3.001, Arabic 2.013, Thai 2.002, Georgian 2.005 and Armenian 2.008
(NotoSans<Script>-Regular.ttf) made the committed packs. They are drawn
without shaping: Arabic as its presentation forms, Thai's marks at their
own place over the letter before; card_line joins, orders and stacks them.

Pillow draws the glyphs with FreeType. Each glyph is cropped to its ink and
kept at 16 levels, two pixels a byte."""
import os
import struct
import sys
import unicodedata

from PIL import ImageFont

DISTANCE_PX = 26
ROAD_PX = 18

ASCII = list(range(0x20, 0x7F))
EXTRA = [0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2026]
DISTANCE_CHARS = ASCII + [0x2026]
GREEK = [0x386] + list(range(0x388, 0x38B)) + [0x38C] + list(range(0x38E, 0x3A2)) + list(range(0x3A3, 0x3CF))
CYRILLIC = list(range(0x400, 0x460)) + list(range(0x490, 0x4A0))
ROAD_CHARS = ASCII + list(range(0xA0, 0x100)) + list(range(0x100, 0x180)) + GREEK + CYRILLIC + EXTRA
# accented Latin letters past the fonts: Latin Extended-B and Additional
FOLDED = list(range(0x180, 0x250)) + list(range(0x1E00, 0x1F00))


def glyphs(path, px, chars, index=0, layout=None):
    font = ImageFont.truetype(path, px, index=index, layout_engine=layout)
    ascent, descent = font.getmetrics()
    out = []
    for cp in chars:
        ch = chr(cp)
        mask, (ox, oy) = font.getmask2(ch, mode='L')
        w, h = mask.size
        data = bytes(mask)
        # crop to the ink
        rows = [y for y in range(h) if any(data[y * w:(y + 1) * w])]
        cols = [x for x in range(w) if any(data[y * w + x] for y in range(h))]
        adv = font.getlength(ch)
        if not rows:
            out.append((cp, adv, 0, 0, 0, 0, b''))
            continue
        x0, x1, y0, y1 = cols[0], cols[-1] + 1, rows[0], rows[-1] + 1
        px4 = []
        for y in range(y0, y1):
            for x in range(x0, x1):
                px4.append((data[y * w + x] * 15 + 127) // 255)
        if len(px4) % 2:
            px4.append(0)
        packed = bytes(px4[i] << 4 | px4[i + 1] for i in range(0, len(px4), 2))
        # the picture's top-left from the pen at the baseline
        out.append((cp, adv, ox + x0, oy + y0 - ascent, x1 - x0, y1 - y0, packed))
    return ascent, descent, out


def emit(name, path, px, chars, w):
    ascent, descent, gl = glyphs(path, px, chars)
    bits = bytearray()
    w(f'const CardGlyph k{name}Glyphs[] = {{\n')
    for cp, adv, x, y, gw, gh, packed in gl:
        w(f'    {{0x{cp:04x}, {round(adv * 16)}, {x}, {y}, {gw}, {gh}, {len(bits)}}},\n')
        bits += packed
    w('};\n')
    w(f'const uint8_t k{name}Bits[] = {{\n')
    for i in range(0, len(bits), 24):
        w('    ' + ', '.join(f'0x{b:02x}' for b in bits[i:i + 24]) + ',\n')
    w('};\n')
    w(f'const CardFont k{name}Font = {{{px}, {ascent}, {descent}, k{name}Glyphs, '
      f'sizeof k{name}Glyphs / sizeof k{name}Glyphs[0], k{name}Bits}};\n\n')


def fold_table(chars):
    have = set(chars)
    out = []
    for cp in FOLDED:
        base = unicodedata.normalize('NFD', chr(cp))[0]
        if ord(base) != cp and ord(base) in have:
            out.append((cp, ord(base)))
    return out

# ---- the road font's other scripts: one pack file each (card_pack.h) ----

PACK_MAGIC = b'WOCF'
PACK_VERSION = 1


def dbcs(enc, leads, trails):
    """The characters of a double-byte set, by its lead and trail bytes."""
    out = set()
    for a in leads:
        for b in trails:
            try:
                out.add(ord(bytes([a, b]).decode(enc)))
            except UnicodeDecodeError:
                pass
    return out


def han(cps):
    return sorted(c for c in cps if 0x4E00 <= c <= 0x9FFF)


# CJK punctuation: 、。〈〉《》「」『』【】〔〕
CJK_PUNCT = [0x3001, 0x3002] + list(range(0x3008, 0x3012)) + [0x3014, 0x3015]
# kana, 々〆〇, 〜 and ・ (Japanese)
KANA = (list(range(0x3041, 0x3097)) + list(range(0x309B, 0x309F)) + list(range(0x30A1, 0x30FB)) +
        list(range(0x30FB, 0x30FF)) + [0x3003, 0x3005, 0x3006, 0x3007, 0x301C])
# KS X 1001's 2,350 Hangul syllables, the Korean everyday set
HANGUL = sorted(c for c in dbcs('euc_kr', range(0xB0, 0xC9), range(0xA1, 0xFF)) if 0xAC00 <= c <= 0xD7A3)
# JIS X 0208's kanji, levels 1 and 2 (6,355: place names use level 2)
JIS_KANJI = han(dbcs('euc_jp', range(0xB0, 0xF5), range(0xA1, 0xFF)))
# GB 2312's hanzi, levels 1 and 2 (6,763)
GB_HANZI = han(dbcs('gb2312', range(0xB0, 0xF8), range(0xA1, 0xFF)))
# Big5's level 1, the frequently used hanzi (5,401)
BIG5_HANZI = han(dbcs('big5', range(0xA4, 0xC7), list(range(0x40, 0x7F)) + list(range(0xA1, 0xFF))))
HEBREW = list(range(0x5D0, 0x5EB)) + [0x5BE, 0x5F3, 0x5F4]
# Arabic, Persian and Urdu letters (drawn as their presentation forms), the
# digits and the punctuation
ARABIC_LETTERS = (list(range(0x621, 0x63B)) + list(range(0x641, 0x64B)) +
                  [0x679, 0x67E, 0x686, 0x688, 0x691, 0x698, 0x6A9, 0x6AF, 0x6BA, 0x6BE, 0x6C1, 0x6CC, 0x6D2])
ARABIC_OTHER = ([0x60C, 0x61B, 0x61F, 0x640] + list(range(0x660, 0x66D)) + [0x6D4] + list(range(0x6F0, 0x6FA)))
THAI = list(range(0xE01, 0xE3B)) + list(range(0xE3F, 0xE5C))
GEORGIAN = list(range(0x10D0, 0x1100))
ARMENIAN = list(range(0x531, 0x557)) + list(range(0x559, 0x560)) + list(range(0x561, 0x588)) + [0x589, 0x58A]


def arabic_forms():
    """The presentation forms (Arabic Presentation Forms-A and -B) of
    ARABIC_LETTERS and the lam-alef ligatures."""
    letters = set(ARABIC_LETTERS)
    out = []
    for cp in list(range(0xFB50, 0xFE00)) + list(range(0xFE70, 0xFF00)):
        d = unicodedata.decomposition(chr(cp)).split()
        if len(d) < 2 or d[0] not in ('<isolated>', '<final>', '<initial>', '<medial>'):
            continue
        base = [int(x, 16) for x in d[1:]]
        if (len(base) == 1 and base[0] in letters) or (base[0] == 0x644 and len(base) == 2 and base[1] in letters):
            out.append(cp)
    return out


CJK = 'NotoSansCJK-Regular.ttc'
# tag: (font file, face in a collection or None, code points)
PACKS = {
    'ko': (CJK, 'Noto Sans CJK KR', HANGUL),
    'ja': (CJK, 'Noto Sans CJK JP', KANA + CJK_PUNCT + JIS_KANJI),
    'zh-hans': (CJK, 'Noto Sans CJK SC', CJK_PUNCT + GB_HANZI),
    'zh-hant': (CJK, 'Noto Sans CJK TC', CJK_PUNCT + BIG5_HANZI),
    'he': ('NotoSansHebrew-Regular.ttf', None, HEBREW),
    'ar': ('NotoSansArabic-Regular.ttf', None, ARABIC_OTHER + arabic_forms()),
    'th': ('NotoSansThai-Regular.ttf', None, THAI),
    'ka': ('NotoSansGeorgian-Regular.ttf', None, GEORGIAN),
    'hy': ('NotoSansArmenian-Regular.ttf', None, ARMENIAN),
}


def face_index(path, name):
    """The index of the face called name in a collection."""
    for index in range(32):
        try:
            font = ImageFont.truetype(path, ROAD_PX, index=index)
        except OSError:
            break
        if font.getname()[0] == name:
            return index
    sys.exit(f'{path}: no face {name}')


def pack(path, index, chars):
    """A pack file: its header, the glyphs (CardGlyph's layout, little-endian)
    and their pictures."""
    from fontTools.ttLib import TTFont
    cmap = TTFont(path, fontNumber=index).getBestCmap()
    missing = [f'{c:04x}' for c in chars if c not in cmap]
    if missing:
        sys.exit(f'{path}: no glyph for {" ".join(missing[:20])}')
    chars = sorted(set(chars))
    ascent, descent, gl = glyphs(path, ROAD_PX, chars, index, ImageFont.Layout.BASIC)
    table, bits = bytearray(), bytearray()
    for cp, adv, x, y, gw, gh, packed in gl:
        table += struct.pack('<HhbbBBI', cp, round(adv * 16), x, y, gw, gh, len(bits))
        bits += packed
    head = struct.pack('<4sHHhhII', PACK_MAGIC, PACK_VERSION, ROAD_PX, ascent, descent, len(gl), len(bits))
    return head + table + bits


def write_packs(src, out):
    os.makedirs(out, exist_ok=True)
    for tag, (name, face, chars) in PACKS.items():
        path = os.path.join(src, name)
        index = face_index(path, face) if face else 0
        data = pack(path, index, chars)
        with open(os.path.join(out, f'card-{tag}.font'), 'wb') as f:
            f.write(data)
        print(f'card-{tag}.font: {len(set(chars))} glyphs, {len(data)} bytes', file=sys.stderr)


def main():
    if len(sys.argv) == 4 and sys.argv[1] == 'packs':
        write_packs(sys.argv[2], sys.argv[3])
        return
    if len(sys.argv) != 3:
        sys.exit('usage: card_font.py Roboto-Bold.ttf Roboto-Regular.ttf > src/card_font_data.cpp\n'
                 '       card_font.py packs <font folder> fonts')
    w = sys.stdout.write
    w('// SPDX-License-Identifier: GPL-3.0-or-later AND Apache-2.0\n')
    w('/* Written by tools/card_font.py: the turn card\'s fonts, drawn from\n'
      ' * Roboto (Copyright 2011 Google Inc., Apache License 2.0,\n'
      ' * LICENSES/Apache-2.0.txt). Do not edit by hand. */\n')
    w('#include "card_font.h"\n\nnamespace woc {\n\nnamespace {\n\n')
    emit('Distance', sys.argv[1], DISTANCE_PX, DISTANCE_CHARS, w)
    emit('Road', sys.argv[2], ROAD_PX, ROAD_CHARS, w)
    w('}  // namespace\n\n')
    w('const uint16_t kFold[][2] = {\n')
    table = fold_table(ROAD_CHARS)
    for i in range(0, len(table), 6):
        w('    ' + ' '.join(f'{{0x{a:04x}, 0x{b:04x}}},' for a, b in table[i:i + 6]) + '\n')
    w('};\n\n')
    w('uint32_t card_fold(uint32_t cp)\n{\n'
      '    size_t lo = 0, hi = sizeof kFold / sizeof kFold[0];\n'
      '    while (lo < hi) {\n'
      '        const size_t mid = (lo + hi) / 2;\n'
      '        if (kFold[mid][0] < cp)\n'
      '            lo = mid + 1;\n'
      '        else\n'
      '            hi = mid;\n'
      '    }\n'
      '    return lo < sizeof kFold / sizeof kFold[0] && kFold[lo][0] == cp ? kFold[lo][1] : 0;\n'
      '}\n\n')
    w('const CardFont &card_font_distance() { return kDistanceFont; }\n')
    w('const CardFont &card_font_road() { return kRoadFont; }\n\n')
    w('}  // namespace woc\n')


if __name__ == '__main__':
    main()
