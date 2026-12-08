// SPDX-License-Identifier: GPL-3.0-or-later
#include "card_pack.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stddef.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "log.h"

namespace woc {

static_assert(sizeof(CardGlyph) == 12 && offsetof(CardGlyph, adv16) == 2 && offsetof(CardGlyph, x) == 4 &&
                  offsetof(CardGlyph, w) == 6 && offsetof(CardGlyph, off) == 8,
              "a pack's glyphs are CardGlyphs as they are in memory");

namespace {

const size_t kHead = 20;
/* the largest pack is about 1.2 MB */
const size_t kMaxSize = 8u << 20;

struct Slot {
    bool tried = false;
    void *map = nullptr;
    size_t len = 0, bits = 0;
    CardFont font{};
};

Slot g_slots[(int)CardPack::Count];
std::string g_dir;
bool g_dir_set = false;
/* the CJK region the last line that told one apart was in; Count: none */
CardPack g_cjk = CardPack::Count;

const char *const kTags[] = {"ko", "ja", "zh-hans", "zh-hant", "he", "ar", "th", "ka", "hy"};
static_assert(sizeof kTags / sizeof kTags[0] == (size_t)CardPack::Count, "a tag for each pack");

std::string pack_dir()
{
    if (g_dir_set)
        return g_dir;
    char exe[PATH_MAX];
    const ssize_t n = readlink("/proc/self/exe", exe, sizeof exe);
    if (n <= 0 || n >= (ssize_t)sizeof exe)
        return "fonts";
    exe[n] = 0;
    const char *slash = strrchr(exe, '/');
    return (slash ? std::string(exe, slash - exe) : std::string(".")) + "/fonts";
}

template <typename T>
T get(const uint8_t *p)
{
    T v;
    memcpy(&v, p, sizeof v);
    return v;
}

/* maps the pack's file; false, with why, where it is not one */
bool map_pack(CardPack p, Slot *s, std::string *why)
{
    const std::string path = pack_dir() + "/card-" + kTags[(int)p] + ".font";
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        *why = path + ": " + strerror(errno);
        return false;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < (off_t)kHead || st.st_size > (off_t)kMaxSize) {
        close(fd);
        *why = path + ": not a pack (size)";
        return false;
    }
    const size_t len = (size_t)st.st_size;
    void *map = mmap(nullptr, len, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) {
        *why = path + ": " + strerror(errno);
        return false;
    }
    /* a line reads a few scattered glyphs: only their pages from the file,
     * none around them */
    madvise(map, len, MADV_RANDOM);
    const uint8_t *b = (const uint8_t *)map;
    const uint32_t count = get<uint32_t>(b + 12), bits = get<uint32_t>(b + 16);
    if (memcmp(b, "WOCF", 4) != 0 || get<uint16_t>(b + 4) != 1 || count == 0 || count > 65536 ||
        kHead + (uint64_t)count * sizeof(CardGlyph) + bits != len) {
        munmap(map, len);
        *why = path + ": not a pack";
        return false;
    }
    s->map = map;
    s->len = len;
    s->bits = bits;
    s->font.px = get<uint16_t>(b + 6);
    s->font.ascent = get<int16_t>(b + 8);
    s->font.descent = get<int16_t>(b + 10);
    s->font.glyphs = (const CardGlyph *)(b + kHead);
    s->font.count = count;
    s->font.bits = b + kHead + (size_t)count * sizeof(CardGlyph);
    return true;
}

}  // namespace

const CardGlyph *card_pack_glyph(CardPack p, uint32_t cp, const CardFont **font)
{
    Slot &s = g_slots[(int)p];
    if (!s.tried) {
        s.tried = true;
        std::string why;
        if (!map_pack(p, &s, &why))
            log_warn("card font %s: %s; its letters show as ?", kTags[(int)p], why.c_str());
    }
    if (!s.map)
        return nullptr;
    const CardGlyph *g = card_glyph(s.font, cp);
    /* a picture past the pack's end: none (the binary search touches only
     * the table's pages it passes, so the pack is checked glyph by glyph) */
    if (!g || g->adv16 < 0 || (uint64_t)g->off + ((unsigned)g->w * g->h + 1) / 2 > s.bits)
        return nullptr;
    *font = &s.font;
    return g;
}

void card_cjk_order(const std::vector<uint32_t> &cjk, CardPack out[3])
{
    bool kana = false;
    for (uint32_t cp : cjk)
        kana = kana || (cp >= 0x3040 && cp <= 0x30FF);
    if (kana)
        g_cjk = CardPack::Ja;
    CardPack order[4] = {g_cjk, CardPack::ZhHans, CardPack::ZhHant, CardPack::Ja};
    int n = 0;
    for (CardPack p : order) {
        bool seen = p == CardPack::Count;
        for (int i = 0; i < n && !seen; i++)
            seen = out[i] == p;
        if (!seen)
            out[n++] = p;
    }
    for (int i = 0; i < 3; i++) {
        bool all = true;
        for (size_t k = 0; k < cjk.size() && all; k++) {
            const CardFont *f;
            all = card_pack_glyph(out[i], cjk[k], &f) != nullptr;
        }
        if (all) {
            if (i > 0)
                g_cjk = out[i];
            const CardPack lead = out[i];
            for (int j = i; j > 0; j--)
                out[j] = out[j - 1];
            out[0] = lead;
            return;
        }
    }
}

void card_pack_dir(const std::string &dir)
{
    g_cjk = CardPack::Count;
    for (Slot &s : g_slots) {
        if (s.map)
            munmap(s.map, s.len);
        s = Slot();
    }
    g_dir = dir;
    g_dir_set = !dir.empty();
}

bool card_pack_mapped(CardPack p)
{
    return g_slots[(int)p].map != nullptr;
}

}  // namespace woc
