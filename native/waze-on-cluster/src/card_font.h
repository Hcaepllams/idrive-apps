// SPDX-License-Identifier: GPL-3.0-or-later
/* The turn card's text (turn_card.h): two fonts of antialiased glyph
 * pictures, the distance's and the road's, and the one-line layout the card
 * needs.
 *
 * The glyphs are drawn ahead of time from Roboto (tools/card_font.py writes
 * card_font_data.cpp; Apache License 2.0, LICENSES/Apache-2.0.txt), at 16
 * levels of coverage: nothing to read or rasterise on the car. The distance's
 * font has ASCII; the road's adds Latin-1, Latin Extended-A, Greek and
 * Cyrillic, and draws other scripts from packs it maps the first time a
 * road name needs one (card_pack.h): Korean, Japanese, Chinese (Simplified
 * and Traditional), Hebrew, Arabic, Thai, Georgian and Armenian. A letter
 * none of them has is drawn as its base letter when it is an accented Latin
 * one (card_fold), anything else as '?'. */
#ifndef WOC_CARD_FONT_H
#define WOC_CARD_FONT_H

#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>

namespace woc {

struct CardGlyph {
    uint16_t cp;     /* the code point; a font's glyphs go up by it */
    int16_t adv16;   /* the advance, in 1/16 px */
    int8_t x, y;     /* the picture's top-left from the pen on the baseline */
    uint8_t w, h;    /* the picture; 0 x 0 for a space */
    uint32_t off;    /* its first byte in the font's bits: 4-bit coverage, two
                        pixels a byte (the first in the high nibble), row after
                        row, padded to a byte at the picture's end */
};

struct CardFont {
    int px, ascent, descent;
    const CardGlyph *glyphs;
    size_t count;
    const uint8_t *bits;
};

const CardFont &card_font_distance();
const CardFont &card_font_road();

/* The glyph of cp in f, or nullptr. */
const CardGlyph *card_glyph(const CardFont &f, uint32_t cp);
/* The base letter of an accented Latin letter outside Latin-1 and Latin
 * Extended-A (Vietnamese, Latin Extended-B and Additional), or 0. */
uint32_t card_fold(uint32_t cp);
/* Coverage 0-255 of pixel (x, y) of g's picture. */
uint8_t card_glyph_px(const CardFont &f, const CardGlyph &g, int x, int y);

/* The code points of utf8; a sequence that is not UTF-8 is U+FFFD. */
std::vector<uint32_t> utf8_points(const std::string &utf8);

/* One glyph of a laid-out line, its pen at x16 (1/16 px) from the line's
 * start, from font f (the line's, or a pack's), dy px below the baseline
 * (a Thai tone mark raised over a vowel: negative). */
struct CardRun {
    const CardGlyph *g;
    int x16;
    const CardFont *f;
    int dy;
};

/* utf8 as one line of f: control characters as spaces, a run of spaces as
 * one, a glyph the font lacks from a pack (the road's font) or folded or
 * '?'; combining marks, joiners and direction marks that have no glyph
 * dropped; fullwidth ASCII as ASCII. Arabic letters joined (their
 * presentation forms, lam-alef as one), Thai tone marks over a vowel raised,
 * and a line with Hebrew or Arabic in display order (the Unicode
 * bidirectional algorithm for one line with no embeddings: the line's
 * direction from its first strong letter, numbers left to right, brackets
 * mirrored). A line wider than max_px is cut before a letter (not before
 * its marks) and ended with an ellipsis (U+2026; "..." where the font has
 * none) at the line's end, spaces before it dropped, the letter before the
 * cut joined as a last one. *width_px gets the line's width. */
std::vector<CardRun> card_line(const CardFont &f, const std::string &utf8, int max_px, int *width_px);

}  // namespace woc

#endif
