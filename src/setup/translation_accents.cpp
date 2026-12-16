#include "setup/translation_accents.h"

#include "recomp/rarc.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>

namespace setup::accents {
namespace {

using Bytes = std::vector<std::uint8_t>;

struct Message {
    std::uint16_t event, index;
    std::uint32_t crc;
    std::uint16_t first;
    std::uint8_t count;
};
struct DolString {
    std::uint32_t address;
    std::uint16_t length;
    std::uint32_t crc;
    std::uint16_t first;
    std::uint8_t count;
};
#include "setup/translation_accents.inc"

// JumpmanClub Brasil's Brazilian Portuguese translation v1.0.
constexpr const char* kPatchSha1 = "8b3c47e2726d5aa8d9d6e9a95444216465074b42";

// The font: a ResFONT in the main.dol's data, 32x32 cells, 4-bit intensity in 8x8 tiles, 8x8
// cells per 256x256 sheet; it draws two-byte Shift-JIS codes as well as ASCII.
constexpr std::uint32_t kFont = 0x80306560;
constexpr size_t kFontSize = 186240, kGlyphs = 0x4A0, kWidths = 0x2D4AC, kSheet = 0x8000;
constexpr std::uint32_t kFontCrc = 0x46233D61;

// The accented letters, in kAccents' order (capitals follow the lower-case ones). Each takes the
// place of a Japanese character that the USA game never draws: its code and its glyph.
struct Letter {
    char base, mark;
    std::uint16_t code, glyph;
};
constexpr Letter kLetters[24] = {
    {'a', '\'', 0x95C2, 343}, {'a', '`', 0x88B5, 344}, {'a', '^', 0x9364, 345},  {'a', '~', 0x93C7, 346},
    {'e', '\'', 0x89E6, 347}, {'e', '^', 0x8CB9, 348}, {'i', '\'', 0x94AD, 349}, {'o', '\'', 0x955C, 350},
    {'o', '^', 0x8F5D, 351},  {'o', '~', 0x8D9E, 352}, {'u', '\'', 0x96CA, 353}, {'c', ',', 0x90E0, 354},
    {'A', '\'', 0x8EA6, 355}, {'A', '`', 0x8F91, 356}, {'A', '^', 0x8EE6, 357},  {'A', '~', 0x91CC, 358},
    {'E', '\'', 0x8E77, 359}, {'E', '^', 0x8FAC, 324}, {'I', '\'', 0x9492, 325}, {'O', '\'', 0x938C, 326},
    {'O', '^', 0x90BC, 327},  {'O', '~', 0x93EC, 328}, {'U', '\'', 0x966B, 329}, {'C', ',', 0x8A47, 330},
};

std::uint32_t crc32(const std::uint8_t* p, size_t n) {
    std::uint32_t c = ~0u;
    while (n--) {
        c ^= *p++;
        for (int i = 0; i < 8; i++) c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0);
    }
    return ~c;
}

std::uint32_t be32(const std::uint8_t* p) {
    return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 | p[3];
}

// `size` bytes at a guest address inside one data section of the main.dol.
std::uint8_t* dolAt(Bytes& dol, std::uint32_t address, size_t size) {
    if (dol.size() < 0x100) return nullptr;
    for (size_t s = 7; s < 18; s++) {
        const std::uint32_t off = be32(&dol[s * 4]), at = be32(&dol[0x48 + s * 4]), len = be32(&dol[0x90 + s * 4]);
        if (address < at || address - at >= len || size > len - (address - at)) continue;
        const std::uint64_t o = std::uint64_t(off) + (address - at);
        return o + size <= dol.size() ? &dol[size_t(o)] : nullptr;
    }
    return nullptr;
}

// ---- Glyphs ---------------------------------------------------------------------------------
using Glyph = std::array<std::array<int, 32>, 32>;  // [y][x], 0-15

std::uint8_t& texel(std::uint8_t* font, int glyph, int x, int y) {
    const int cell = glyph % 64, px = cell % 8 * 32 + x, py = cell / 8 * 32 + y;
    return font[kGlyphs + size_t(glyph / 64) * kSheet + size_t((py / 8 * 32 + px / 8) * 32 + py % 8 * 4 + px % 8 / 2)];
}
Glyph readGlyph(std::uint8_t* font, int glyph) {
    Glyph g;
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) g[y][x] = x % 2 ? texel(font, glyph, x, y) & 15 : texel(font, glyph, x, y) >> 4;
    return g;
}
void writeGlyph(std::uint8_t* font, int glyph, const Glyph& g) {
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x += 2) texel(font, glyph, x, y) = std::uint8_t(g[y][x] << 4 | g[y][x + 1]);
}

struct Point {
    float x, y;
};
// A round-ended stroke through the points, antialiased like the font's own letters.
void stroke(Glyph& g, const std::vector<Point>& pts, float radius) {
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) {
            float d = 1e9f;
            for (size_t i = 0; i + 1 < pts.size(); i++) {
                const float dx = pts[i + 1].x - pts[i].x, dy = pts[i + 1].y - pts[i].y;
                const float px = x + 0.5f - pts[i].x, py = y + 0.5f - pts[i].y;
                const float t = std::clamp((px * dx + py * dy) / (dx * dx + dy * dy), 0.0f, 1.0f);
                d = std::min(d, std::hypot(px - t * dx, py - t * dy));
            }
            g[y][x] = std::max(g[y][x], int(std::lround(std::clamp(radius + 0.5f - d, 0.0f, 1.0f) * 15.0f)));
        }
}

// Rows 2-28 of a capital squeezed into rows 8.6-28, which leaves room for the accent above.
void lowerCapital(Glyph& g) {
    constexpr float top = 8.6f, scale = 26.0f / (28.0f - top);
    const Glyph from = g;
    for (int y = 0; y < 28; y++)
        for (int x = 0; x < 32; x++) {
            if (y + 1 <= top) {
                g[y][x] = 0;
                continue;
            }
            const float a = 2 + (std::max(float(y), top) - top) * scale, b = 2 + (y + 1 - top) * scale;
            float sum = 0;
            for (int s = int(a); s < b && s < 32; s++) sum += (std::min(b, s + 1.0f) - std::max(a, float(s))) * from[s][x];
            g[y][x] = std::min(15, int(std::lround(sum / scale)));
        }
}

int baseGlyph(char c) { return c >= 'a' ? 36 + c - 'a' : 10 + c - 'A'; }

Glyph drawLetter(std::uint8_t* font, const Letter& l) {
    const bool capital = l.base >= 'A' && l.base <= 'Z';
    Glyph g = readGlyph(font, baseGlyph(l.base));
    if (l.mark != ',' && capital) lowerCapital(g);
    if (l.base == 'i')  // the accent replaces the dot
        for (int y = 0; y < 10; y++) g[y].fill(0);
    int left = 32, right = 0;
    for (const auto& row : g)
        for (int x = 0; x < 32; x++)
            if (row[x] >= 4) left = std::min(left, x), right = std::max(right, x + 1);
    const float c = (left + right) / 2.0f;
    const float top = capital ? 0.9f : 1.7f, bottom = capital ? 6.2f : 7.4f, r = capital ? 1.25f : 1.35f;
    switch (l.mark) {
    case '\'': stroke(g, {{c + 1.9f, top + r}, {c - 1.1f, bottom - r + 0.3f}}, r); break;
    case '`': stroke(g, {{c - 1.9f, top + r}, {c + 1.1f, bottom - r + 0.3f}}, r); break;
    case '^': stroke(g, {{c - 3.1f, bottom - r}, {c, top + r}, {c + 3.1f, bottom - r}}, r * 0.92f); break;
    case '~': {
        std::vector<Point> wave;
        for (int i = 0; i <= 24; i++)
            wave.push_back({c - 4.2f + 8.4f * float(i) / 24, (top + bottom) / 2 - 1.25f * std::sin(6.2831853f * float(i) / 24)});
        stroke(g, wave, r * 0.95f);
        break;
    }
    case ',':
        stroke(g, {{c + 0.5f, 27.5f}, {c + 0.3f, 28.9f}, {c + 2.2f, 29.7f}, {c + 1.7f, 30.7f}, {c - 0.7f, 30.9f}}, 0.75f);
        break;
    }
    return g;
}

// ---- Texts ----------------------------------------------------------------------------------
// The text with its letters replaced by the accented ones' two-byte codes.
Bytes corrected(const std::uint8_t* text, size_t size, size_t first, size_t count) {
    Bytes out;
    size_t from = 0;
    for (size_t i = first; i < first + count; i++) {
        const size_t at = kAccents[i] & 0x7FF;
        const std::uint16_t code = kLetters[kAccents[i] >> 11].code;
        out.insert(out.end(), text + from, text + at);
        out.push_back(std::uint8_t(code >> 8));
        out.push_back(std::uint8_t(code));
        // (A few letters already had their accent, in UTF-8, which the game cannot show.)
        from = at + (text[at] == 0xC3 ? 2 : 1);
    }
    out.insert(out.end(), text + from, text + size);
    return out;
}

}  // namespace

bool known(const std::string& patchSha1) { return patchSha1 == kPatchSha1; }

bool applyToDol(Bytes& dol) {
    std::uint8_t* font = dolAt(dol, kFont, kFontSize);
    if (!font || crc32(font, kFontSize) != kFontCrc) return false;
    for (const Letter& l : kLetters) {
        const int base = baseGlyph(l.base);
        writeGlyph(font, l.glyph, drawLetter(font, l));
        std::memcpy(font + kWidths + l.glyph * 2, font + kWidths + base * 2, 2);  // same width: lines keep theirs
    }
    for (const DolString& s : kDolStrings) {
        // (One more byte per accent must fit before the padding's last zero.)
        std::uint8_t* at = dolAt(dol, s.address, size_t(s.length) + s.count + 1);
        if (!at || crc32(at, s.length) != s.crc) continue;
        if (std::any_of(at + s.length, at + s.length + s.count + 1, [](std::uint8_t b) { return b != 0; })) continue;
        const Bytes text = corrected(at, s.length, s.first, s.count);
        std::copy(text.begin(), text.end(), at);
    }
    return true;
}

int applyToEvent(const std::string& path, Bytes& file) {
    int event = 0, end = 0;
    if (std::sscanf(path.c_str(), "/Event/event%d.szp%n", &event, &end) != 1 || size_t(end) != path.size()) return 0;
    const auto first = std::find_if(std::begin(kMessages), std::end(kMessages), [&](const Message& m) { return m.event == event; });
    if (first == std::end(kMessages)) return 0;
    recomp::rarc::Archive arc;
    if (!arc.parse(recomp::rarc::decompress(file))) return 0;
    recomp::rarc::Item* dir = arc.find("message");
    if (!dir || !dir->dir) return 0;
    int done = 0;
    for (recomp::rarc::Item& table : arc.nodes[size_t(dir->node)].items) {
        if (table.dir) continue;
        // Messages are separated by CR LF.
        Bytes out;
        const Bytes& in = table.data;
        size_t start = 0;
        for (int index = 0;; index++) {
            size_t stop = start;
            while (stop < in.size() && !(in[stop] == '\r' && stop + 1 < in.size() && in[stop + 1] == '\n')) stop++;
            const size_t size = stop - start;
            const auto m = std::find_if(first, std::end(kMessages), [&](const Message& e) { return e.event == event && e.index == index; });
            if (m != std::end(kMessages) && crc32(in.data() + start, size) == m->crc) {
                const Bytes text = corrected(in.data() + start, size, m->first, m->count);
                out.insert(out.end(), text.begin(), text.end());
                done++;
            } else {
                out.insert(out.end(), in.begin() + std::ptrdiff_t(start), in.begin() + std::ptrdiff_t(stop));
            }
            if (stop >= in.size()) break;
            out.push_back('\r');
            out.push_back('\n');
            start = stop + 2;
        }
        table.data = std::move(out);
    }
    if (done) file = recomp::rarc::yay0Compress(arc.build());
    return done;
}

}  // namespace setup::accents
