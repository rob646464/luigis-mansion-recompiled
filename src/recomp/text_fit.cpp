// Mods with their own message texts: lines wider than their box (docs/MODS.md "Texts").
//
// The game never measures dialogue: a line is as long as its text, and what reaches past the
// window's 480 units is cut off by the scissor (fn_800433B4). A mod's lines can be longer than any
// of the game's own. While a mod that changes texts is loaded:
//  - a message of one line is split at the space nearest its middle (the window shows two lines);
//  - in any other message only the line that is too long gets a narrower letter width, with
//    J2DPrint's own font width code (ESC "FX[n]") around it.
// The words themselves are never changed, and neither is any line of the game's own texts: the
// limits below are at least as wide as the widest line of the USA, European (all languages) and
// Japanese discs.
#include "recomp/hle.h"
#include "recomp/mods.h"
#include "recomp/runtime.h"
#include "recomp/version.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace recomp {
namespace {

#define kFont VA(0x803CE434)        // the JUTResFont of every message window
#define kWindowText VA(0x803CE7D0)  // char[4][0x200]: the windows' whole messages
#define kLineStart VA(0x804D84D4)   // u16[4]: where the text a window shows starts in it
constexpr int kFontX = 27;  // fn_8003EC7C: int(32 * 0.85)
// From the first letter to the box's inner edge, in 640x480 units. Window 2 is E. Gadd's call on
// the Game Boy Horror, a narrower box. (The discs' widest lines: 396 of the European one's Spanish
// texts, 354.4 of the USA one's calls.)
constexpr float kBoxWidth = 396.5f, kCallWidth = 354.5f;
constexpr size_t kMaxText = 480;  // fn_8003EF6C / fn_8003EC7C copy to 512-byte buffers behind codes

// The arguments of a hooked call, kept over the guest calls that measure text (they use the same
// registers).
struct KeepArgs {
    Ctx& c;
    u32 r[8];
    double f1;
    explicit KeepArgs(Ctx& ctx) : c(ctx), f1(ctx.f[1]) { std::copy(&c.r[3], &c.r[11], r); }
    ~KeepArgs() {
        std::copy(r, r + 8, &c.r[3]);
        c.f[1] = f1;
    }
};

float limitOf(u32 window) { return window == 2 ? kCallWidth : kBoxWidth; }

// One letter's advance in font cells (J2DPrint::parse), and the cell's width.
int advanceOf(Ctx& c, u32 code) {
    static std::unordered_map<u32, int> sCache;
    if (const auto it = sCache.find(code); it != sCache.end()) return it->second;
    static const u32 sOut = hleAlloc(4), sEntry = guestSymbol("getWidthEntry__10JUTResFontCFiPQ27JUTFont6TWidth");
    const KeepArgs keep(c);
    guestCall(c, sEntry, kFont, code, sOut);
    return sCache[code] = rd8(sOut) + rd8(sOut + 1);
}
int cellOf(Ctx& c) {
    static const int sCell = [&] {
        const KeepArgs keep(c);
        const int w = int(guestCall(c, guestSymbol("getWidth__10JUTResFontCFv"), kFont));
        return w > 0 ? w : 32;
    }();
    return sCell;
}

// The line's length in bytes (up to '\n' or the end), its width, and each letter run's bytes: a code
// ESC + two letters [+ "[...]"] has no width, a byte from 0x80 starts a two-byte letter.
size_t codeLength(std::string_view s, size_t i) {
    size_t n = std::min<size_t>(3, s.size() - i);
    if (i + 3 < s.size() && s[i + 3] == '[') {
        const size_t close = s.find(']', i + 3);
        n = (close == s.npos ? s.size() : close + 1) - i;
    }
    return n;
}
// The European font has one byte per letter, the other two are Shift-JIS.
bool twoBytes(std::string_view line, size_t i) { return u8(line[i]) >= 0x80 && i + 1 < line.size() && !ver::pal(); }
float widthOf(Ctx& c, std::string_view line, int fontX) {
    int cells = 0;
    for (size_t i = 0; i < line.size();) {
        const u8 b = u8(line[i]);
        if (b == 0x1B) {
            i += codeLength(line, i);
        } else if (b < 0x20) {
            i++;
        } else if (twoBytes(line, i)) {
            cells += advanceOf(c, u32(b) << 8 | u8(line[i + 1]));
            i += 2;
        } else {
            cells += advanceOf(c, b);
            i++;
        }
    }
    return float(cells) * float(fontX) / float(cellOf(c));
}

std::string guestString(u32 a, size_t max = kMaxText + 1) {
    std::string s;
    while (s.size() < max) {
        const u8 b = rd8(a + u32(s.size()));
        if (!b) break;
        s += char(b);
    }
    return s;
}
// The same text in a scratch buffer of ours.
u32 toGuest(u32 buffer, const std::string& s) {
    std::memcpy(hostp(buffer), s.c_str(), s.size() + 1);
    return buffer;
}

bool logOn() {
    static const bool sOn = std::getenv("LM_TEXT_FIT_LOG") != nullptr;
    return sOn;
}

}  // namespace

// fn_80043BD4(window, text): a new message for a window.
HLE(fn_80043BD4) {
    const u32 window = c.r[3];
    if (!mods::textChanged() || window > 3) return callOriginal(c, "fn_80043BD4");
    std::string s = guestString(c.r[4]);
    const size_t end = s.find_last_not_of("\r\n");
    const std::string_view line(s.data(), end == s.npos ? 0 : end + 1);
    const float width = line.find('\n') == line.npos ? widthOf(c, line, kFontX) : 0.0f;
    if (width > limitOf(window) && s.size() <= kMaxText) {
        size_t best = 0;
        float bestWidth = width;
        for (size_t i = 0; i < line.size();) {
            if (line[i] == 0x1B) {
                i += codeLength(line, i);
                continue;
            }
            if (line[i] == ' ' && i) {
                const float w = std::max(widthOf(c, line.substr(0, i), kFontX), widthOf(c, line.substr(i + 1), kFontX));
                if (w < bestWidth) best = i, bestWidth = w;
            }
            i += twoBytes(line, i) ? 2 : 1;
        }
        if (best) {
            static const u32 sBuffer = hleAlloc(0x200);
            s[best] = '\n';
            c.r[4] = toGuest(sBuffer, s);
            if (logOn()) std::printf("[text fit] window %u: %.0f units in one line, now two of up to %.0f\n", window, width, bestWidth);
            callOriginal(c, "fn_80043BD4");
            return;
        }
    }
    callOriginal(c, "fn_80043BD4");
}

// fn_8003EF6C(scale f1, x, y, text, ...): the letters (and their shadow) of a message window, called
// with the part of the message typed so far. The line's width is that of the whole line, so it does
// not change while it is typed.
HLE(fn_8003EF6C) {
    if (!mods::textChanged() || c.lr != VA(0x80043724) || c.r[27] > 3) return callOriginal(c, "fn_8003EF6C");
    const u32 window = c.r[27];
    const std::string shown = guestString(c.r[5]);
    const u32 start = rd16(kLineStart + 2 * window);
    const std::string whole = start < 0x200 ? guestString(kWindowText + 0x200 * window + start, 0x200 - start) : std::string();
    if (shown.empty() || whole.compare(0, shown.size(), shown) != 0 || shown.size() > kMaxText)
        return callOriginal(c, "fn_8003EF6C");
    std::string out;
    bool changed = false;
    for (size_t i = 0; i < shown.size();) {
        const size_t eol = std::min(whole.find('\n', i), whole.size());
        const std::string_view line(whole.data() + i, eol - i);
        const size_t n = std::min(eol, shown.size()) - i;
        int fontX = kFontX;
        const float width = widthOf(c, line, fontX);
        while (fontX > 8 && widthOf(c, line, fontX) > limitOf(window)) fontX--;
        if (fontX != kFontX) {
            out += "\x1b" "FX[" + std::to_string(fontX) + "]";
            changed = true;
        }
        out.append(shown, i, n);
        if (fontX != kFontX) out += "\x1b" "FX[" + std::to_string(kFontX) + "]";
        i += n;
        if (i < shown.size()) out += shown[i++];  // '\n'
        if (logOn() && fontX != kFontX) {
            static std::unordered_set<std::string> sSeen;
            if (sSeen.insert(std::string(line)).second)
                std::printf("[text fit] window %u: line of %.0f units, letter width %d/%d\n", window, width, fontX, kFontX);
        }
    }
    if (!changed || out.size() > kMaxText) return callOriginal(c, "fn_8003EF6C");
    static const u32 sBuffer = hleAlloc(0x200);
    c.r[5] = toGuest(sBuffer, out);
    callOriginal(c, "fn_8003EF6C");
}

}  // namespace recomp
