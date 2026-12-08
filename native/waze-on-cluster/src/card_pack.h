// SPDX-License-Identifier: GPL-3.0-or-later
/* The road font's other scripts (card_font.h): one file of glyph pictures
 * per script, fonts/card-<tag>.font beside the program, drawn ahead of time
 * from Noto (tools/card_font.py; SIL Open Font License 1.1,
 * LICENSES/OFL-1.1.txt).
 *
 * A pack is mapped read-only the first time a road name has a letter of its
 * script, and stays mapped: a car whose road names are Latin, Greek or
 * Cyrillic never opens one, and the pages of a mapped pack are read from
 * the file only as glyphs on them are drawn. Nothing is written. A pack that
 * is missing or not a pack is tried once and its letters are '?'.
 *
 * The file, little-endian:
 *   "WOCF", u16 version (1), u16 px, i16 ascent, i16 descent, u32 count,
 *   u32 bits (bytes), then count CardGlyphs as card_font.h lays them out, in
 *   order of code point, then the pictures. */
#ifndef WOC_CARD_PACK_H
#define WOC_CARD_PACK_H

#include <stdint.h>

#include <string>
#include <vector>

#include "card_font.h"

namespace woc {

enum class CardPack {
    Ko,       /* Hangul: KS X 1001's 2,350 syllables (Noto Sans CJK KR) */
    Ja,       /* kana, CJK punctuation and JIS X 0208's kanji (Noto Sans CJK JP) */
    ZhHans,   /* CJK punctuation and GB 2312's hanzi (Noto Sans CJK SC) */
    ZhHant,   /* CJK punctuation and Big5's level 1 hanzi (Noto Sans CJK TC) */
    He,       /* Hebrew letters */
    Ar,       /* Arabic, Persian and Urdu letters as presentation forms, digits */
    Th,       /* Thai */
    Ka,       /* Georgian */
    Hy,       /* Armenian */
    Count,
};

/* The glyph of cp in pack p, mapping the pack at its first use; nullptr
 * where the pack has none, cannot be read, or the glyph's picture is past
 * the pack's end. *font gets the pack's font (its bits for card_glyph_px). */
const CardGlyph *card_pack_glyph(CardPack p, uint32_t cp, const CardFont **font);

/* The packs a line's CJK characters (kana, CJK punctuation, Han; cjk) are
 * drawn from, in order: the first that has every one of them leads, a
 * character it lacks comes from the others. The order: Japanese where the
 * line has kana; otherwise the region of the last line that told one apart
 * (kana, or Han only another region's pack has), then Simplified Chinese,
 * Traditional Chinese, Japanese. */
void card_cjk_order(const std::vector<uint32_t> &cjk, CardPack out[3]);

/* Where the packs are: dir, or with "" the folder "fonts" beside the
 * program (/proc/self/exe). Unmaps the packs mapped so far and forgets
 * the CJK region. */
void card_pack_dir(const std::string &dir);

/* Whether pack p is mapped (tests). */
bool card_pack_mapped(CardPack p);

}  // namespace woc

#endif
