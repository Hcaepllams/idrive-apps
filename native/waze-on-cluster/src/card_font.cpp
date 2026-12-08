// SPDX-License-Identifier: GPL-3.0-or-later
#include "card_font.h"

#include "card_pack.h"

#include <algorithm>

namespace woc {

const CardGlyph *card_glyph(const CardFont &f, uint32_t cp)
{
    size_t lo = 0, hi = f.count;
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (f.glyphs[mid].cp < cp)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < f.count && f.glyphs[lo].cp == cp ? &f.glyphs[lo] : nullptr;
}

uint8_t card_glyph_px(const CardFont &f, const CardGlyph &g, int x, int y)
{
    if (x < 0 || y < 0 || x >= g.w || y >= g.h)
        return 0;
    const size_t i = (size_t)y * g.w + x;
    const uint8_t b = f.bits[g.off + i / 2];
    const uint8_t v = i % 2 ? b & 0x0f : b >> 4;
    return (uint8_t)(v * 17);
}

std::vector<uint32_t> utf8_points(const std::string &utf8)
{
    std::vector<uint32_t> out;
    for (size_t i = 0; i < utf8.size();) {
        const unsigned char c = (unsigned char)utf8[i];
        if (c < 0x80) {
            out.push_back(c);
            i++;
            continue;
        }
        const int n = c >= 0xF8 ? 0 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC2 ? 2 : 0;
        uint32_t cp = n ? c & (0xFF >> (n + 1)) : 0;
        bool whole = n && i + n <= utf8.size();
        for (int k = 1; whole && k < n; k++) {
            const unsigned char t = (unsigned char)utf8[i + k];
            whole = (t & 0xC0) == 0x80;
            cp = cp << 6 | (t & 0x3F);
        }
        /* overlong, a surrogate or past U+10FFFF: not UTF-8 */
        if (whole && ((n == 3 && cp < 0x800) || (n == 4 && (cp < 0x10000 || cp > 0x10FFFF)) ||
                      (cp >= 0xD800 && cp <= 0xDFFF)))
            whole = false;
        if (!whole) {
            out.push_back(0xFFFD);
            i++;
            continue;
        }
        out.push_back(cp);
        i += n;
    }
    return out;
}

namespace {

bool blank(uint32_t cp)
{
    return cp < 0x20 || (cp >= 0x7F && cp < 0xA0) || cp == 0xA0 || cp == 0x2028 || cp == 0x2029 ||
           (cp >= 0x2000 && cp <= 0x200B) || cp == 0x202F || cp == 0x3000;
}

/* Combining marks no font here has (accents written apart, Hebrew points,
 * Arabic vowels), joiners, direction marks and variation selectors: not
 * drawn. ZWNJ (U+200C) still parts two Arabic letters first. */
bool dropped(uint32_t cp)
{
    return (cp >= 0x300 && cp <= 0x36F) || (cp >= 0x591 && cp <= 0x5BD) || cp == 0x5BF || cp == 0x5C1 ||
           cp == 0x5C2 || cp == 0x5C4 || cp == 0x5C5 || cp == 0x5C7 || (cp >= 0x610 && cp <= 0x61A) ||
           (cp >= 0x64B && cp <= 0x65F) || cp == 0x670 || (cp >= 0x6D6 && cp <= 0x6DC) ||
           (cp >= 0x6DF && cp <= 0x6E4) || cp == 0x6E7 || cp == 0x6E8 || (cp >= 0x6EA && cp <= 0x6ED) ||
           (cp >= 0x200C && cp <= 0x200F) || (cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2066 && cp <= 0x2069) ||
           (cp >= 0xFE00 && cp <= 0xFE0F) || cp == 0xFEFF;
}

bool thai_mark(uint32_t cp)
{
    return cp == 0xE31 || (cp >= 0xE34 && cp <= 0xE3A) || (cp >= 0xE47 && cp <= 0xE4E);
}

/* ---- Arabic: each letter's presentation forms (Unicode's Arabic
 * Presentation Forms-A and -B), 0 where it has none ---- */

struct ArabicForms {
    uint16_t cp, isol, fina, init, medi;
};

const ArabicForms kArabic[] = {
    {0x0621, 0xfe80, 0x0000, 0x0000, 0x0000}, {0x0622, 0xfe81, 0xfe82, 0x0000, 0x0000}, {0x0623, 0xfe83, 0xfe84, 0x0000, 0x0000},
    {0x0624, 0xfe85, 0xfe86, 0x0000, 0x0000}, {0x0625, 0xfe87, 0xfe88, 0x0000, 0x0000}, {0x0626, 0xfe89, 0xfe8a, 0xfe8b, 0xfe8c},
    {0x0627, 0xfe8d, 0xfe8e, 0x0000, 0x0000}, {0x0628, 0xfe8f, 0xfe90, 0xfe91, 0xfe92}, {0x0629, 0xfe93, 0xfe94, 0x0000, 0x0000},
    {0x062a, 0xfe95, 0xfe96, 0xfe97, 0xfe98}, {0x062b, 0xfe99, 0xfe9a, 0xfe9b, 0xfe9c}, {0x062c, 0xfe9d, 0xfe9e, 0xfe9f, 0xfea0},
    {0x062d, 0xfea1, 0xfea2, 0xfea3, 0xfea4}, {0x062e, 0xfea5, 0xfea6, 0xfea7, 0xfea8}, {0x062f, 0xfea9, 0xfeaa, 0x0000, 0x0000},
    {0x0630, 0xfeab, 0xfeac, 0x0000, 0x0000}, {0x0631, 0xfead, 0xfeae, 0x0000, 0x0000}, {0x0632, 0xfeaf, 0xfeb0, 0x0000, 0x0000},
    {0x0633, 0xfeb1, 0xfeb2, 0xfeb3, 0xfeb4}, {0x0634, 0xfeb5, 0xfeb6, 0xfeb7, 0xfeb8}, {0x0635, 0xfeb9, 0xfeba, 0xfebb, 0xfebc},
    {0x0636, 0xfebd, 0xfebe, 0xfebf, 0xfec0}, {0x0637, 0xfec1, 0xfec2, 0xfec3, 0xfec4}, {0x0638, 0xfec5, 0xfec6, 0xfec7, 0xfec8},
    {0x0639, 0xfec9, 0xfeca, 0xfecb, 0xfecc}, {0x063a, 0xfecd, 0xfece, 0xfecf, 0xfed0}, {0x0641, 0xfed1, 0xfed2, 0xfed3, 0xfed4},
    {0x0642, 0xfed5, 0xfed6, 0xfed7, 0xfed8}, {0x0643, 0xfed9, 0xfeda, 0xfedb, 0xfedc}, {0x0644, 0xfedd, 0xfede, 0xfedf, 0xfee0},
    {0x0645, 0xfee1, 0xfee2, 0xfee3, 0xfee4}, {0x0646, 0xfee5, 0xfee6, 0xfee7, 0xfee8}, {0x0647, 0xfee9, 0xfeea, 0xfeeb, 0xfeec},
    {0x0648, 0xfeed, 0xfeee, 0x0000, 0x0000}, {0x0649, 0xfeef, 0xfef0, 0xfbe8, 0xfbe9}, {0x064a, 0xfef1, 0xfef2, 0xfef3, 0xfef4},
    {0x0679, 0xfb66, 0xfb67, 0xfb68, 0xfb69}, {0x067e, 0xfb56, 0xfb57, 0xfb58, 0xfb59}, {0x0686, 0xfb7a, 0xfb7b, 0xfb7c, 0xfb7d},
    {0x0688, 0xfb88, 0xfb89, 0x0000, 0x0000}, {0x0691, 0xfb8c, 0xfb8d, 0x0000, 0x0000}, {0x0698, 0xfb8a, 0xfb8b, 0x0000, 0x0000},
    {0x06a9, 0xfb8e, 0xfb8f, 0xfb90, 0xfb91}, {0x06af, 0xfb92, 0xfb93, 0xfb94, 0xfb95}, {0x06ba, 0xfb9e, 0xfb9f, 0x0000, 0x0000},
    {0x06be, 0xfbaa, 0xfbab, 0xfbac, 0xfbad}, {0x06c1, 0xfba6, 0xfba7, 0xfba8, 0xfba9}, {0x06cc, 0xfbfc, 0xfbfd, 0xfbfe, 0xfbff},
    {0x06d2, 0xfbae, 0xfbaf, 0x0000, 0x0000},
};

const ArabicForms *arabic(uint32_t cp)
{
    for (const ArabicForms &a : kArabic)
        if (a.cp == cp)
            return &a;
    return nullptr;
}

/* joins the letter after it (tatweel too) */
bool joins_next(uint32_t cp)
{
    const ArabicForms *a = arabic(cp);
    return cp == 0x640 || (a && a->init);
}

/* joins the letter before it */
bool joins_prev(uint32_t cp)
{
    const ArabicForms *a = arabic(cp);
    return cp == 0x640 || (a && a->fina);
}

/* lam-alef: the ligature's isolated form for lam followed by alef (one of
 * four), its final form one past it; 0 for another letter */
uint32_t lam_alef(uint32_t alef)
{
    return alef == 0x622 ? 0xFEF5 : alef == 0x623 ? 0xFEF7 : alef == 0x625 ? 0xFEF9 : alef == 0x627 ? 0xFEFB : 0;
}

/* each Arabic letter of cps as the form its neighbours ask for; ZWNJ parts
 * two letters and goes */
std::vector<uint32_t> arabic_joined(const std::vector<uint32_t> &cps)
{
    std::vector<uint32_t> out;
    out.reserve(cps.size());
    for (size_t i = 0; i < cps.size(); i++) {
        const uint32_t cp = cps[i];
        if (cp == 0x200C)
            continue;
        const bool prev = i > 0 && joins_next(cps[i - 1]) && joins_prev(cp);
        if (cp == 0x644 && i + 1 < cps.size() && lam_alef(cps[i + 1])) {
            out.push_back(lam_alef(cps[i + 1]) + (prev ? 1 : 0));
            i++;
            continue;
        }
        const ArabicForms *a = arabic(cp);
        if (!a) {
            out.push_back(cp);
            continue;
        }
        const bool next = i + 1 < cps.size() && joins_next(cp) && joins_prev(cps[i + 1]);
        out.push_back(prev && next && a->medi ? a->medi : prev && a->fina ? a->fina : next && a->init ? a->init : a->isol);
    }
    return out;
}

/* ---- scripts and their packs ---- */

bool cjk(uint32_t cp)
{
    return (cp >= 0x3000 && cp <= 0x30FF) || (cp >= 0x4E00 && cp <= 0x9FFF);
}

/* the pack of a code point outside CJK; Count: none */
CardPack pack_of(uint32_t cp)
{
    if (cp >= 0xAC00 && cp <= 0xD7A3)
        return CardPack::Ko;
    if ((cp >= 0x590 && cp <= 0x5FF) || (cp >= 0xFB1D && cp <= 0xFB4F))
        return CardPack::He;
    if ((cp >= 0x600 && cp <= 0x6FF) || (cp >= 0xFB50 && cp <= 0xFDFF) || (cp >= 0xFE70 && cp <= 0xFEFF))
        return CardPack::Ar;
    if (cp >= 0xE00 && cp <= 0xE7F)
        return CardPack::Th;
    if (cp >= 0x10A0 && cp <= 0x10FF)
        return CardPack::Ka;
    if (cp >= 0x530 && cp <= 0x58F)
        return CardPack::Hy;
    return CardPack::Count;
}

/* ---- the bidirectional algorithm, for one line with no embeddings ---- */

enum Bidi { L, R, AL, EN, AN, ES, ET, CS, ON };

Bidi bidi(uint32_t cp)
{
    if (cp >= '0' && cp <= '9')
        return EN;
    if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z'))
        return L;
    if (cp == '+' || cp == '-')
        return ES;
    if (cp == '#' || cp == '$' || cp == '%' || (cp >= 0xA2 && cp <= 0xA5) || cp == 0xB0 || cp == 0xB1 ||
        cp == 0x20AC || cp == 0x2030)
        return ET;
    if (cp == ',' || cp == '.' || cp == ':' || cp == '/' || cp == 0x60C)
        return CS;
    if (cp < 0x80 || (cp >= 0xA0 && cp <= 0xBF) || cp == 0xD7 || cp == 0xF7 || (cp >= 0x2000 && cp <= 0x2BFF) ||
        (cp >= 0x3000 && cp <= 0x303F))
        return ON;
    if (cp >= 0x6F0 && cp <= 0x6F9)
        return EN;
    if ((cp >= 0x660 && cp <= 0x669) || cp == 0x66B || cp == 0x66C)
        return AN;
    if ((cp >= 0x590 && cp <= 0x5FF) || (cp >= 0xFB1D && cp <= 0xFB4F))
        return R;
    if ((cp >= 0x600 && cp <= 0x6FF) || (cp >= 0xFB50 && cp <= 0xFDFF) || (cp >= 0xFE70 && cp <= 0xFEFF))
        return AL;
    return L;
}

uint32_t mirror(uint32_t cp)
{
    static const uint32_t pairs[][2] = {{'(', ')'}, {'[', ']'}, {'{', '}'}, {'<', '>'}, {0xAB, 0xBB}, {0x2039, 0x203A}};
    for (const auto &p : pairs) {
        if (cp == p[0])
            return p[1];
        if (cp == p[1])
            return p[0];
    }
    return 0;
}

/* each item's embedding level (0 left to right, 1 right to left, 2 a
 * number or left-to-right text in right-to-left); rtl: the line's direction */
std::vector<int> bidi_levels(const std::vector<uint32_t> &cps, bool *rtl)
{
    const size_t n = cps.size();
    std::vector<Bidi> t(n);
    *rtl = false;
    bool found = false;
    for (size_t i = 0; i < n; i++) {
        t[i] = bidi(cps[i]);
        if (!found && (t[i] == L || t[i] == R || t[i] == AL)) {
            found = true;
            *rtl = t[i] != L;
        }
    }
    const Bidi sos = *rtl ? R : L;
    /* W2, W3: a number after Arabic is Arabic; Arabic letters are R */
    Bidi strong = sos;
    for (size_t i = 0; i < n; i++) {
        if (t[i] == L || t[i] == R || t[i] == AL)
            strong = t[i];
        if (t[i] == EN && strong == AL)
            t[i] = AN;
    }
    for (Bidi &b : t)
        if (b == AL)
            b = R;
    /* W4: one separator between two numbers of a kind joins them */
    for (size_t i = 1; i + 1 < n; i++) {
        if (t[i - 1] == EN && t[i + 1] == EN && (t[i] == ES || t[i] == CS))
            t[i] = EN;
        else if (t[i - 1] == AN && t[i + 1] == AN && t[i] == CS)
            t[i] = AN;
    }
    /* W5: terminators next to a European number are part of it */
    for (size_t i = 0; i < n; i++) {
        if (t[i] != ET)
            continue;
        size_t j = i;
        while (j < n && t[j] == ET)
            j++;
        const bool en = (i > 0 && t[i - 1] == EN) || (j < n && t[j] == EN);
        for (size_t k = i; k < j; k++)
            t[k] = en ? EN : ON;
        i = j - 1;
    }
    /* W6: other separators are neutral; W7: a number after left-to-right
     * text is left to right */
    strong = sos;
    for (size_t i = 0; i < n; i++) {
        if (t[i] == ES || t[i] == CS || t[i] == ET)
            t[i] = ON;
        if (t[i] == L || t[i] == R)
            strong = t[i];
        if (t[i] == EN && strong == L)
            t[i] = L;
    }
    /* N1, N2: neutrals between two of a direction take it (numbers count as
     * R), others the line's */
    for (size_t i = 0; i < n; i++) {
        if (t[i] != ON)
            continue;
        size_t j = i;
        while (j < n && t[j] == ON)
            j++;
        const Bidi before = i == 0 ? sos : t[i - 1] == L ? L : R;
        const Bidi after = j == n ? sos : t[j] == L ? L : R;
        for (size_t k = i; k < j; k++)
            t[k] = before == after ? before : sos;
        i = j - 1;
    }
    /* I1, I2 */
    std::vector<int> level(n);
    for (size_t i = 0; i < n; i++)
        level[i] = *rtl ? (t[i] == R ? 1 : 2) : (t[i] == L ? 0 : t[i] == R ? 1 : 2);
    return level;
}

/* L2: from the highest level down to the lowest odd one, each run at that
 * level or higher reversed */
template <typename T>
void bidi_reorder(std::vector<T> *items, const std::vector<int> &level)
{
    int hi = 0, lo_odd = 99;
    for (int l : level) {
        hi = l > hi ? l : hi;
        if (l % 2)
            lo_odd = l < lo_odd ? l : lo_odd;
    }
    std::vector<int> lv = level;
    for (int at = hi; at >= lo_odd && at > 0; at--)
        for (size_t i = 0; i < items->size(); i++) {
            if (lv[i] < at)
                continue;
            size_t j = i;
            while (j < items->size() && lv[j] >= at)
                j++;
            std::reverse(items->begin() + i, items->begin() + j);
            std::reverse(lv.begin() + i, lv.begin() + j);
            i = j;
        }
}

/* the ink's right edge or the pen's, whichever is further, in 1/16 px */
int right16(const CardRun &r)
{
    const int pen = r.x16 + r.g->adv16, ink = r.g->w ? r.x16 + (r.g->x + r.g->w) * 16 : pen;
    return ink > pen ? ink : pen;
}

struct Layout {
    const CardFont &f;
    bool packs;            /* the road's font: the packs too */
    CardPack cjk_order[3]; /* where the line has CJK */

    const CardGlyph *glyph(uint32_t cp, const CardFont **gf) const
    {
        *gf = &f;
        if (const CardGlyph *g = card_glyph(f, cp))
            return g;
        if (card_fold(cp))
            if (const CardGlyph *g = card_glyph(f, card_fold(cp)))
                return g;
        if (packs) {
            if (cjk(cp)) {
                for (CardPack p : cjk_order)
                    if (const CardGlyph *g = card_pack_glyph(p, cp, gf))
                        return g;
            } else if (pack_of(cp) != CardPack::Count) {
                if (const CardGlyph *g = card_pack_glyph(pack_of(cp), cp, gf))
                    return g;
            }
        }
        *gf = &f;
        return card_glyph(f, '?');
    }

    /* the first n of cps, then the ellipsis where ell, laid out */
    std::vector<CardRun> lay(const std::vector<uint32_t> &cps, size_t n, bool ell) const
    {
        std::vector<uint32_t> text(cps.begin(), cps.begin() + n);
        if (packs)
            text = arabic_joined(text);
        else
            text.erase(std::remove(text.begin(), text.end(), 0x200C), text.end());
        std::vector<uint32_t> shown;   /* each run's code point, for the order */
        std::vector<CardRun> runs;
        for (size_t i = 0; i < text.size(); i++) {
            const CardFont *gf;
            const CardGlyph *g = glyph(text[i], &gf);
            if (!g)
                continue;
            int dy = 0;
            /* a Thai tone mark over a vowel above, or over SARA AM's ring:
             * above it */
            if (text[i] >= 0xE48 && text[i] <= 0xE4C && gf != &f && !runs.empty()) {
                const CardGlyph *below = nullptr;
                const CardFont *bf;
                const uint32_t prev = shown.back();
                if (prev == 0xE31 || (prev >= 0xE34 && prev <= 0xE37) || prev == 0xE47)
                    below = runs.back().g;
                else if (i + 1 < text.size() && text[i + 1] == 0xE33)
                    below = glyph(0xE33, &bf);
                if (below && below->h && g->h)
                    dy = std::min(0, below->y - 1 - (g->y + g->h));
            }
            runs.push_back({g, 0, gf, dy});
            shown.push_back(text[i]);
        }
        if (ell) {
            const CardGlyph *e = card_glyph(f, 0x2026), *d = card_glyph(f, '.');
            for (int k = 0; k < (e ? 1 : d ? 3 : 0); k++) {
                runs.push_back({e ? e : d, 0, &f, 0});
                shown.push_back(0x2026);
            }
        }
        bool any_rtl = false;
        for (uint32_t cp : shown) {
            const Bidi b = bidi(cp);
            any_rtl = any_rtl || b == R || b == AL || b == AN;
        }
        if (any_rtl) {
            bool rtl;
            const std::vector<int> level = bidi_levels(shown, &rtl);
            for (size_t i = 0; i < runs.size(); i++)
                if (level[i] % 2 && mirror(shown[i]))
                    if (const CardGlyph *m = card_glyph(f, mirror(shown[i]))) {
                        runs[i].g = m;
                        runs[i].f = &f;
                    }
            bidi_reorder(&runs, level);
        }
        int x16 = 0;
        for (CardRun &r : runs) {
            r.x16 = x16;
            x16 += r.g->adv16;
        }
        return runs;
    }
};

int width16(const std::vector<CardRun> &runs)
{
    int right = 0;
    for (const CardRun &r : runs)
        right = std::max(right, right16(r));
    return right;
}

}  // namespace

std::vector<CardRun> card_line(const CardFont &f, const std::string &utf8, int max_px, int *width_px)
{
    std::vector<uint32_t> cps;
    bool space = true;   /* drops leading spaces and runs of them */
    for (uint32_t cp : utf8_points(utf8)) {
        if (blank(cp))
            cp = ' ';
        if (cp >= 0xFF01 && cp <= 0xFF5E)
            cp -= 0xFEE0;   /* fullwidth ASCII */
        if (dropped(cp) && (cp != 0x200C || space))
            continue;
        if (cp == ' ') {
            if (space)
                continue;
            space = true;
        } else if (cp != 0x200C) {
            space = false;
        }
        cps.push_back(cp);
    }
    while (!cps.empty() && (cps.back() == ' ' || cps.back() == 0x200C))
        cps.pop_back();

    Layout lay{f, &f == &card_font_road(), {CardPack::ZhHans, CardPack::ZhHant, CardPack::Ja}};
    if (lay.packs) {
        std::vector<uint32_t> line_cjk;
        for (uint32_t cp : cps)
            if (cjk(cp) && !card_glyph(f, cp))
                line_cjk.push_back(cp);
        if (!line_cjk.empty())
            card_cjk_order(line_cjk, lay.cjk_order);
    }

    std::vector<CardRun> runs = lay.lay(cps, cps.size(), false);
    if (width16(runs) > max_px * 16) {
        /* the longest start that fits with the ellipsis, cut before a
         * letter that is not a mark (nor SARA AM), not after a space: a binary search
         * of the cuts, a start's width growing with its length */
        std::vector<size_t> cuts;
        for (size_t k = 1; k < cps.size(); k++)
            if (!thai_mark(cps[k]) && cps[k] != 0xE33 && cps[k - 1] != ' ' && cps[k - 1] != 0x200C)
                cuts.push_back(k);
        std::vector<CardRun> best = lay.lay(cps, 0, true);
        size_t lo = 0, hi = cuts.size();   /* the first lo cuts fit */
        while (lo < hi) {
            const size_t mid = (lo + hi + 1) / 2;
            std::vector<CardRun> r = lay.lay(cps, cuts[mid - 1], true);
            if (width16(r) <= max_px * 16) {
                lo = mid;
                best.swap(r);
            } else {
                hi = mid - 1;
            }
        }
        runs.swap(best);
    }
    if (width_px)
        *width_px = (width16(runs) + 15) / 16;
    return runs;
}

}  // namespace woc
