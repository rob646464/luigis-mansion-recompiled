// Button prompts for the controller in use (F1 > Controls > Ports; docs/CONTROLS.md "Button prompts").
//
// The game draws its button prompts from textures: the A/B/X/Y/Z/L/R and stick icons, and file
// select's "X Button ... Erase" / "Y Button ... Copy" lines with the button inside the text. Each
// is replaced through Aurora's texture replacement (the same keys as Dolphin texture packs: XXH64
// of the texels as stored, size, format) by a 4x picture showing port 1's controller's symbol for
// the input the GameCube control is bound to (controls::promptPad): remapping A to Circle shows
// Circle. Icons are the controller symbol alone. Text lines are built from the game's own texels
// (noted at GXInitTexObj, decoded, scaled 4x), with the GameCube button cleared and the symbol drawn
// in its place, so no game graphics ship with the port.
//
// Which textures hold a button, and where, comes from Universal Dynamic Input's Luigi's Mansion
// entry (Venomalia and contributors, CC0 1.0, https://github.com/Venomalia/UniversalDynamicInput),
// as do the controller symbols (its "Text-Outlines" style, data/button_prompts/<family>/<input>.png,
// imported by tools/button_prompts/import_glyphs.py). The USA and European games share these
// textures; the Japanese game's text lines differ and keep the game's own pictures.
//
// The replacements outrank texture packs. A GameCube controller, no gamepad on port 1 (keyboard)
// and "GameCube" in the menu register nothing: Aurora then sees exactly what it did before.
//
// Test aids: LM_PROMPTS=auto|gamecube|xbox|playstation|nintendo overrides the setting (not saved);
// LM_PROMPTS_LOG=1 logs each rebuild and each text picture first seen; LM_PROMPTS_DUMP=<dir> writes
// every picture built as <dir>/<family>_<texture hash>.png and the game's text pictures as game_<hash>.png.
#include "recomp/button_prompts.h"

#include "port/install.h"
#include "port/settings.h"
#include "recomp/controls.h"
#include "recomp/ui_scale.h"

#include <dolphin/gx.h>  // GXTexObj for aurora/texture.hpp
#include <aurora/texture.hpp>
#include <imgui.h>
#include <png.h>
#include <xxhash.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <ostream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace recomp {
void log(const char* fmt, ...);  // runtime.cpp
}

namespace recomp::prompts {
namespace {

using controls::PromptControl;
using controls::PromptFamily;
using controls::PromptPad;

// ---- the game's textures with a button in them ---------------------------------------------

constexpr u32 kScale = 4;  // replacement size: 4x the game's texture

struct Tex {
    u64 hash;           // XXH64 of the texels as the game stores them (Dolphin's texture hash)
    u16 w, h;           // game texture size
    u8 fmt;             // GX texture format (0 = I4, 2 = IA4)
    u8 control;         // PromptControl
    u16 x1, y1, x2, y2; // the button's box in the 4x picture
    bool text;          // text line: the rest of the picture is the game's own
};

// From Universal Dynamic Input's "Luigis Mansion" (UniversalDIT_Text-Outlines.json).
constexpr Tex kTex[] = {
    // Button icons, 32x40 I4.
    {0xfd2658c0eb51ddcbull, 32, 40, 0, controls::pcA, 0, 0, 128, 160, false},
    {0xfb86344405fe50c6ull, 32, 40, 0, controls::pcB, 0, 0, 128, 160, false},
    {0x5f0c8609b0518747ull, 32, 40, 0, controls::pcX, 0, 0, 128, 160, false},
    {0x7307f27684eb6d6dull, 32, 40, 0, controls::pcY, 0, 0, 128, 160, false},
    {0x5b0fec70ecabd99bull, 32, 40, 0, controls::pcZ, 0, 0, 128, 160, false},
    {0xf79e861421f7c886ull, 32, 40, 0, controls::pcL, 0, 0, 128, 160, false},
    {0x8e2f555e363eecf5ull, 32, 40, 0, controls::pcR, 0, 0, 128, 160, false},
    // Stick icons, 40x40 I4.
    {0xe4c7e95d6bbd21dcull, 40, 40, 0, controls::pcStick, 0, 0, 160, 160, false},
    {0x09df12143d0294fbull, 40, 40, 0, controls::pcCStick, 0, 0, 160, 160, false},
    // Button icons, 32x32 IA4.
    {0xcc440787468ff6edull, 32, 32, 2, controls::pcA, 24, 24, 104, 104, false},
    {0x64e4d18946b98270ull, 32, 32, 2, controls::pcB, 24, 24, 104, 104, false},
    {0x5cea8edf11af832bull, 32, 32, 2, controls::pcX, 24, 24, 104, 104, false},
    {0xc7b1d608758e9913ull, 32, 32, 2, controls::pcY, 24, 24, 104, 104, false},
    {0x5bd2714e0add5f73ull, 32, 32, 2, controls::pcZ, 24, 24, 104, 104, false},
    {0xa1652015b4596608ull, 32, 32, 2, controls::pcCStick, 0, 0, 128, 128, false},
    // File select's "X/Y Button ... Erase/Copy" lines in English, French, German, Spanish and
    // Italian, 240x40 IA4.
    {0x5ce312378c7d8086ull, 240, 40, 2, controls::pcX, 69, 40, 154, 130, true},
    {0x04ce22c0badd4e1eull, 240, 40, 2, controls::pcX, 469, 40, 544, 130, true},
    {0x3755be6c55c3bc36ull, 240, 40, 2, controls::pcX, 437, 40, 522, 130, true},
    {0xc6147278f1a9704cull, 240, 40, 2, controls::pcX, 415, 40, 500, 130, true},
    {0xcb853145a0e33d58ull, 240, 40, 2, controls::pcX, 176, 40, 256, 130, true},
    {0x786a02065b982501ull, 240, 40, 2, controls::pcY, 43, 40, 128, 130, true},
    {0x0b4d5f1ae7fd6e25ull, 240, 40, 2, controls::pcY, 539, 40, 624, 130, true},
    {0x5d1dc6035fd83d79ull, 240, 40, 2, controls::pcY, 457, 40, 536, 130, true},
    {0x7599a39b84100420ull, 240, 40, 2, controls::pcY, 200, 40, 285, 130, true},
    {0x2959175c1294891cull, 240, 40, 2, controls::pcY, 440, 40, 525, 130, true},
};
constexpr int kTexCount = int(std::size(kTex));
constexpr int kTextCount = [] {
    int n = 0;
    for (const Tex& t : kTex) n += t.text;
    return n;
}();

// Above every texture pack (texture_packs.cpp gives packs 1..n).
constexpr int32_t kPriority = 1 << 30;

// ---- settings -------------------------------------------------------------------------------

enum Mode : int { mAuto, mGameCube, mXbox, mPlayStation, mNintendo, kModes };
constexpr const char* kModeIds[kModes] = {"auto", "gamecube", "xbox", "playstation", "nintendo"};
constexpr const char* kModeLabels[kModes] = {"Automatic", "GameCube (the game's own)", "Xbox", "PlayStation",
                                             "Nintendo Switch"};

std::atomic<int> sMode{mAuto};  // saved
int sForcedMode = -1;           // LM_PROMPTS (not saved)

int modeFromId(const char* v) {
    for (int i = 0; i < kModes; i++)
        if (std::strcmp(v, kModeIds[i]) == 0) return i;
    return -1;
}

void resetConf() { sMode = mAuto; }

void loadConf(const std::string& section, const std::string& key, const std::string& value) {
    if (section != "button_prompts" || key != "mode") return;
    if (const int m = modeFromId(value.c_str()); m >= 0) sMode = m;
}

void saveConf(std::ostream& out) {
    out << "\n[button_prompts]\n";
    out << "mode=" << kModeIds[sMode.load()] << "\n";
}

const bool sRegistered = [] {
    port::addSettingsExtension({&resetConf, &loadConf, &saveConf});
    return true;
}();

// ---- pictures -------------------------------------------------------------------------------

struct Image {
    u32 w = 0, h = 0;
    std::vector<u8> px;  // RGBA8 rows, straight alpha
};

constexpr const char* kFamilyDirs[] = {"xbox", "playstation", "nintendo"};
constexpr const char* kGlyphIds[] = {"south", "east", "west", "north", "back", "start", "leftstick", "rightstick",
                                     "leftshoulder", "rightshoulder", "dpup", "dpdown", "dpleft", "dpright",
                                     "lefttrigger", "righttrigger", "left_stick", "right_stick"};
constexpr int kGlyphCount = int(std::size(kGlyphIds));
std::array<std::array<Image, kGlyphCount>, 3> sGlyphs;  // [family - 1][glyph]

bool loadPng(const std::filesystem::path& path, Image& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    const std::vector<char> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    png_image img{};
    img.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&img, bytes.data(), bytes.size())) return false;
    img.format = PNG_FORMAT_RGBA;
    out.w = img.width;
    out.h = img.height;
    out.px.resize(PNG_IMAGE_SIZE(img));
    if (!png_image_finish_read(&img, nullptr, out.px.data(), 0, nullptr)) {
        png_image_free(&img);
        out = {};
        return false;
    }
    return true;
}

int glyphIndex(const char* input) {
    if (!input) return -1;
    // Stick axes show the stick; trigger axes their own symbol.
    if (!std::strcmp(input, "leftx") || !std::strcmp(input, "lefty")) input = "left_stick";
    if (!std::strcmp(input, "rightx") || !std::strcmp(input, "righty")) input = "right_stick";
    for (int i = 0; i < kGlyphCount; i++)
        if (!std::strcmp(input, kGlyphIds[i])) return i;
    return -1;  // paddles, touchpad...: no symbol, the game's own picture stays
}

// Scales src (premultiplied while filtering, so edges do not darken) to w x h: area average when
// shrinking, bilinear when growing.
Image resample(const Image& src, u32 w, u32 h) {
    Image out{w, h, std::vector<u8>(size_t(w) * h * 4)};
    if (!src.w || !src.h || !w || !h) return out;
    std::vector<float> pm(size_t(src.w) * src.h * 4);
    for (size_t i = 0; i < size_t(src.w) * src.h; i++) {
        const float a = src.px[i * 4 + 3] / 255.0f;
        for (int c = 0; c < 3; c++) pm[i * 4 + c] = src.px[i * 4 + c] / 255.0f * a;
        pm[i * 4 + 3] = a;
    }
    const float sx = float(src.w) / w, sy = float(src.h) / h;
    for (u32 y = 0; y < h; y++) {
        for (u32 x = 0; x < w; x++) {
            float acc[4] = {};
            if (sx > 1.0f || sy > 1.0f) {
                const float x0 = x * sx, x1 = (x + 1) * sx, y0 = y * sy, y1 = (y + 1) * sy;
                float area = 0.0f;
                for (u32 yy = u32(y0); yy < std::min(src.h, u32(std::ceil(y1))); yy++) {
                    const float wy = std::min(y1, yy + 1.0f) - std::max(y0, float(yy));
                    for (u32 xx = u32(x0); xx < std::min(src.w, u32(std::ceil(x1))); xx++) {
                        const float wgt = wy * (std::min(x1, xx + 1.0f) - std::max(x0, float(xx)));
                        for (int c = 0; c < 4; c++) acc[c] += pm[(size_t(yy) * src.w + xx) * 4 + c] * wgt;
                        area += wgt;
                    }
                }
                for (float& v : acc) v /= std::max(area, 1e-6f);
            } else {
                const float fx = std::clamp((x + 0.5f) * sx - 0.5f, 0.0f, float(src.w - 1));
                const float fy = std::clamp((y + 0.5f) * sy - 0.5f, 0.0f, float(src.h - 1));
                const u32 ix = u32(fx), iy = u32(fy), jx = std::min(ix + 1, src.w - 1), jy = std::min(iy + 1, src.h - 1);
                const float tx = fx - ix, ty = fy - iy;
                for (int c = 0; c < 4; c++) {
                    const float a = pm[(size_t(iy) * src.w + ix) * 4 + c], b = pm[(size_t(iy) * src.w + jx) * 4 + c];
                    const float d = pm[(size_t(jy) * src.w + ix) * 4 + c], e = pm[(size_t(jy) * src.w + jx) * 4 + c];
                    acc[c] = (a + (b - a) * tx) * (1 - ty) + (d + (e - d) * tx) * ty;
                }
            }
            u8* o = &out.px[(size_t(y) * w + x) * 4];
            const float a = acc[3];
            for (int c = 0; c < 3; c++) o[c] = u8(std::lround(std::clamp(a > 0 ? acc[c] / a : 0.0f, 0.0f, 1.0f) * 255));
            o[3] = u8(std::lround(std::clamp(a, 0.0f, 1.0f) * 255));
        }
    }
    return out;
}

// src over dst at (x, y), straight alpha.
void over(Image& dst, const Image& src, u32 x, u32 y) {
    for (u32 j = 0; j < src.h && y + j < dst.h; j++) {
        for (u32 i = 0; i < src.w && x + i < dst.w; i++) {
            const u8* s = &src.px[(size_t(j) * src.w + i) * 4];
            u8* d = &dst.px[(size_t(y + j) * dst.w + x + i) * 4];
            const float sa = s[3] / 255.0f, da = d[3] / 255.0f, oa = sa + da * (1 - sa);
            for (int c = 0; c < 3; c++)
                d[c] = oa > 0 ? u8(std::lround((s[c] * sa + d[c] * da * (1 - sa)) / oa)) : 0;
            d[3] = u8(std::lround(oa * 255));
        }
    }
}

// The game's IA4 texels (8x4 blocks, alpha in the high nibble) as RGBA.
Image decodeIA4(const u8* src, u32 w, u32 h) {
    Image out{w, h, std::vector<u8>(size_t(w) * h * 4)};
    for (u32 by = 0; by < h; by += 4)
        for (u32 bx = 0; bx < w; bx += 8)
            for (u32 y = by; y < by + 4; y++)
                for (u32 x = bx; x < bx + 8; x++) {
                    const u8 v = *src++;
                    u8* o = &out.px[(size_t(y) * w + x) * 4];
                    o[0] = o[1] = o[2] = u8((v & 0xF) * 17);
                    o[3] = u8((v >> 4) * 17);
                }
    return out;
}

// ---- state ----------------------------------------------------------------------------------

bool sInit = false;
bool sLog = false;
std::filesystem::path sDumpDir;  // LM_PROMPTS_DUMP
std::string sGameId;

std::mutex sCaptureMutex;  // sOriginals, sNewCapture (guest thread notes, host thread builds)
std::array<Image, kTexCount> sOriginals;  // text lines: the game's texels, decoded
bool sNewCapture = false;
std::atomic<int> sCaptured{0};

struct Built {
    std::vector<u8> px;  // must outlive the registration
    aurora::texture::ReplacementRegistration reg;
};
std::array<Built, kTexCount> sBuilt;
struct Retired {
    std::vector<u8> px;
    u64 frame;
};
std::deque<Retired> sRetired;  // unregistered pictures, freed a few frames later
u64 sFrame = 0;
PromptPad sShown;
bool sShownValid = false;

aurora::texture::TextureSourceKey keyOf(const Tex& t) {
    return {.textureHash = t.hash, .tlutHash = 0, .width = t.w, .height = t.h, .format = t.fmt, .hasTlut = false};
}

void drop(int i) {
    Built& b = sBuilt[i];
    if (!b.reg.id) return;
    aurora::texture::unregister_replacement(b.reg);
    sRetired.push_back({std::move(b.px), sFrame});
    b = {};
}

// The game's button letter in a text line (game texels): its white strokes found in the box,
// grown by the black outline the font draws around them. The box alone misses a pixel or two
// where the letter touches the next character ("X-Knopf", "Botón X..."). One flag per texel.
std::vector<u8> letterMask(const Tex& t, const Image& src) {
    const u32 w = src.w, h = src.h;
    std::vector<u8> white(size_t(w) * h), mask(size_t(w) * h);
    // Strokes: light texels, their grey edges included (the outline is black).
    for (size_t p = 0; p < white.size(); p++) white[p] = src.px[p * 4] >= 100 && src.px[p * 4 + 3] >= 128;
    const u32 bx1 = t.x1 / kScale, by1 = t.y1 / kScale;
    const u32 bx2 = std::min(w, (t.x2 + kScale - 1) / kScale), by2 = std::min(h, (t.y2 + kScale - 1) / kScale);
    // The largest stroke group with a texel in the box (8-connected) is the letter.
    std::vector<int> label(size_t(w) * h, -1);
    std::vector<u32> stack;
    int best = -1;
    size_t bestSize = 0;
    std::vector<std::vector<u32>> groups;
    for (u32 y = by1; y < by2; y++) {
        for (u32 x = bx1; x < bx2; x++) {
            const u32 start = y * w + x;
            if (!white[start] || label[start] >= 0) continue;
            const int id = int(groups.size());
            groups.emplace_back();
            stack.assign(1, start);
            label[start] = id;
            while (!stack.empty()) {
                const u32 p = stack.back();
                stack.pop_back();
                groups[id].push_back(p);
                const u32 px = p % w, py = p / w;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) {
                        const int qx = int(px) + dx, qy = int(py) + dy;
                        if (qx < 0 || qy < 0 || qx >= int(w) || qy >= int(h)) continue;
                        const u32 q = u32(qy) * w + u32(qx);
                        if (white[q] && label[q] < 0) {
                            label[q] = id;
                            stack.push_back(q);
                        }
                    }
            }
            if (groups[id].size() > bestSize) {
                bestSize = groups[id].size();
                best = id;
            }
        }
    }
    if (best < 0) return mask;
    constexpr int kOutline = 2;  // texels of black outline around the strokes
    auto grow = [&](u32 p, std::vector<u8>& out) {
        const int px = int(p % w), py = int(p / w);
        for (int dy = -kOutline; dy <= kOutline; dy++)
            for (int dx = -kOutline; dx <= kOutline; dx++) {
                const int x = px + dx, y = py + dy;
                if (x >= 0 && y >= 0 && x < int(w) && y < int(h)) out[size_t(y) * w + x] = 1;
            }
    };
    // Outline shared with a neighbouring character (the hyphen of "-Knopf") stays: it is theirs too.
    std::vector<u8> others(size_t(w) * h);
    for (u32 p = 0; p < w * h; p++)
        if (white[p] && label[p] != best) grow(p, others);
    for (const u32 p : groups[best]) grow(p, mask);
    for (u32 p = 0; p < w * h; p++)  // the letter's grey edge texels go even there
        if (label[p] != best && (white[p] || (others[p] && src.px[p * 4] < 80))) mask[p] = 0;
    return mask;
}

// The 4x picture of kTex[i] with glyph g; empty when it cannot be built (yet).
Image compose(int i, const Image& glyph, const Image* original) {
    const Tex& t = kTex[i];
    const u32 w = t.w * kScale, h = t.h * kScale;
    Image pic = original ? resample(*original, w, h) : Image{w, h, std::vector<u8>(size_t(w) * h * 4)};
    for (u32 y = t.y1; y < std::min<u32>(t.y2, h); y++)  // clear the GameCube button
        std::memset(&pic.px[(size_t(y) * w + t.x1) * 4], 0, size_t(std::min<u32>(t.x2, w) - t.x1) * 4);
    if (original) {
        const std::vector<u8> mask = letterMask(t, *original);
        for (u32 y = 0; y < h; y++)
            for (u32 x = 0; x < w; x++)
                if (mask[size_t(y / kScale) * original->w + x / kScale]) std::memset(&pic.px[(size_t(y) * w + x) * 4], 0, 4);
    }
    const u32 bw = t.x2 - t.x1, bh = t.y2 - t.y1;
    const float s = std::min(float(bw) / glyph.w, float(bh) / glyph.h);
    const u32 gw = std::max(1u, u32(std::lround(glyph.w * s))), gh = std::max(1u, u32(std::lround(glyph.h * s)));
    over(pic, resample(glyph, gw, gh), t.x1 + (bw - gw) / 2, t.y1 + (bh - gh) / 2);
    return pic;
}

const char* familyName(PromptFamily f) {
    switch (f) {
    case PromptFamily::Xbox: return "Xbox";
    case PromptFamily::PlayStation: return "PlayStation";
    case PromptFamily::Nintendo: return "Nintendo";
    default: return "GameCube";
    }
}

void rebuild(const PromptPad& pad) {
    const int fam = pad.family == PromptFamily::GameCube ? -1 : int(pad.family) - 1;
    std::lock_guard lk(sCaptureMutex);
    int registered = 0;
    for (int i = 0; i < kTexCount; i++) {
        const Tex& t = kTex[i];
        const int g = fam < 0 ? -1 : glyphIndex(pad.input[t.control]);
        const Image* glyph = g >= 0 ? &sGlyphs[fam][g] : nullptr;
        const Image* original = t.text ? &sOriginals[i] : nullptr;
        if (!glyph || glyph->px.empty() || (original && original->px.empty())) {
            drop(i);
            continue;
        }
        Image pic = compose(i, *glyph, original);
        if (!sDumpDir.empty()) {
            char name[64];
            std::snprintf(name, sizeof name, "%s_%016llx.png", kFamilyDirs[fam], (unsigned long long)t.hash);
            png_image img{};
            img.version = PNG_IMAGE_VERSION;
            img.width = pic.w;
            img.height = pic.h;
            img.format = PNG_FORMAT_RGBA;
            std::error_code ec;
            std::filesystem::create_directories(sDumpDir, ec);
            png_image_write_to_file(&img, (sDumpDir / name).string().c_str(), 0, pic.px.data(), 0, nullptr);
        }
        Built next{std::move(pic.px), {}};
        char label[64];
        std::snprintf(label, sizeof label, "button prompt %016llx", (unsigned long long)t.hash);
        next.reg = aurora::texture::register_replacement(
            keyOf(t),
            {.bytes = {next.px.data(), next.px.size()}, .width = pic.w, .height = pic.h, .mipCount = 1,
             .gxFormat = GX_TF_RGBA8_PC, .label = label},
            {.priority = kPriority});
        drop(i);
        if (next.reg.id) {
            sBuilt[i] = std::move(next);
            registered++;
        }
    }
    if (sLog || registered || sShownValid) {
        std::string inputs;
        for (int c = 0; c < controls::kPromptControls; c++)
            inputs += std::string(c ? " " : "") + (pad.input[c] ? pad.input[c] : "-");
        log("[prompts] %s symbols, %d of %d pictures replaced (%d of %d text lines seen; inputs %s)",
            familyName(pad.family), registered, kTexCount, sCaptured.load(), kTextCount, inputs.c_str());
    }
}

PromptFamily forcedFamily(int mode) {
    switch (mode) {
    case mXbox: return PromptFamily::Xbox;
    case mPlayStation: return PromptFamily::PlayStation;
    case mNintendo: return PromptFamily::Nintendo;
    default: return PromptFamily::GameCube;  // automatic
    }
}

}  // namespace

void init(const char* gameId) {
    sGameId = gameId ? gameId : "";
    if (const char* v = std::getenv("LM_PROMPTS"); v && *v) sForcedMode = modeFromId(v);
    if (const char* v = std::getenv("LM_PROMPTS_LOG"); v && *v && *v != '0') sLog = true;
    if (const char* v = std::getenv("LM_PROMPTS_DUMP"); v && *v) sDumpDir = v;
    const std::filesystem::path root = port::exeDir() / "button_prompts";
    int loaded = 0;
    for (int f = 0; f < 3; f++)
        for (int g = 0; g < kGlyphCount; g++)
            loaded += loadPng(root / kFamilyDirs[f] / (std::string(kGlyphIds[g]) + ".png"), sGlyphs[f][g]);
    log("[prompts] %d of %d controller symbols loaded from %s", loaded, 3 * kGlyphCount, root.string().c_str());
    sInit = loaded > 0;
}

void shutdown() {
    if (!sInit) return;
    sInit = false;
    for (int i = 0; i < kTexCount; i++) drop(i);
    sRetired.clear();
}

void hostFrame() {
    if (!sInit) return;
    sFrame++;
    while (!sRetired.empty() && sFrame - sRetired.front().frame > 8) sRetired.pop_front();
    const int mode = sForcedMode >= 0 ? sForcedMode : sMode.load();
    const PromptPad pad = mode == mGameCube ? PromptPad{} : controls::promptPad(forcedFamily(mode));
    bool newCapture;
    {
        std::lock_guard lk(sCaptureMutex);
        newCapture = std::exchange(sNewCapture, false);
    }
    if (sShownValid && pad == sShown && !newCapture) return;
    rebuild(pad);
    sShown = pad;
    sShownValid = true;
}

void noteTexture(const void* image, u32 width, u32 height, u32 gxFormat) {
    // Only file select's text lines (240x40 IA4) need the game's texels; once each.
    if (!sInit || width != 240 || height != 40 || gxFormat != GX_TF_IA4 || !image) return;
    if (sCaptured.load(std::memory_order_relaxed) >= kTextCount) return;
    const u64 hash = XXH64(image, size_t(width) * height, 0);  // IA4: 1 byte per texel, 8x4 blocks fit
    for (int i = 0; i < kTexCount; i++) {
        if (!kTex[i].text || kTex[i].hash != hash) continue;
        std::lock_guard lk(sCaptureMutex);
        if (!sOriginals[i].px.empty()) return;
        sOriginals[i] = decodeIA4(static_cast<const u8*>(image), width, height);
        if (!sDumpDir.empty()) {  // the game's picture, for checking the button boxes
            char name[64];
            std::snprintf(name, sizeof name, "game_%016llx.png", (unsigned long long)hash);
            png_image img{};
            img.version = PNG_IMAGE_VERSION;
            img.width = width;
            img.height = height;
            img.format = PNG_FORMAT_RGBA;
            std::error_code ec;
            std::filesystem::create_directories(sDumpDir, ec);
            png_image_write_to_file(&img, (sDumpDir / name).string().c_str(), 0, sOriginals[i].px.data(), 0, nullptr);
        }
        sNewCapture = true;
        sCaptured++;
        if (sLog) log("[prompts] text line %016llx seen", (unsigned long long)hash);
        return;
    }
}

bool drawMenu() {
    int mode = sMode.load();
    bool changed = false;
    ImGui::SetNextItemWidth(220 * recomp::ui::scale());
    if (ImGui::BeginCombo("Button prompts", kModeLabels[mode])) {
        for (int i = 0; i < kModes; i++) {
            if (ImGui::Selectable(kModeLabels[i], mode == i) && mode != i) {
                sMode = i;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip(
        "The button pictures in the game (file select's Copy/Erase lines, the A/B/X/Y/Z/L/R and stick icons).\n"
        "Automatic: the symbols of port 1's controller (Xbox, PlayStation or Nintendo) for the buttons the\n"
        "GameCube controls are bound to. A GameCube controller or the keyboard alone keep the game's own.\n"
        "Button names written out in the game's text (\"Control Stick\") stay as they are.");
    if (sForcedMode >= 0) ImGui::TextDisabled("(LM_PROMPTS=%s overrides this)", kModeIds[sForcedMode]);
    return changed;
}

}  // namespace recomp::prompts
