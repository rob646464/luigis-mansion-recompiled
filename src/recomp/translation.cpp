#include "recomp/translation.h"

#include "port/dol.h"
#include "port/install.h"
#include "port/settings.h"
#include "port/vcdiff.h"
#include "recomp/menu.h"
#include "recomp/runtime.h"

#include <aurora/aurora.h>
#include <imgui.h>
#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <sstream>
#include <utility>
#include <vector>

namespace recomp::translation {
namespace {

// Patches known by their SHA-1: shown by language and team instead of the file name.
struct Known {
    const char* sha1;
    const char* name;  // (install.ini keeps it: it also tells which patch is installed)
};
constexpr Known kKnown[] = {
    {"8b3c47e2726d5aa8d9d6e9a95444216465074b42", "Português (Brasil), JumpmanClub Brasil v1.0"},
};
constexpr const char* kPtBrPage = "https://www.jumpmanclubbrasil.com.br/post/luigi-mansion-gamecube";

constexpr std::uintmax_t kMaxPatch = 256u << 20;
constexpr s32 kEntryBase = 0x54000000;  // virtual FST entries (HM 0x40000000 ... unused2 0x50000000)

struct File {
    std::string path;
    std::vector<u8> bytes;
};
struct Data {
    u32 addr;
    std::vector<u8> bytes;
};
// Filled before the game starts (load), constant afterwards.
std::vector<File> sFiles;
std::vector<Data> sData;

std::mutex sPickM;
std::optional<std::string> sPicked;
std::string sPickError;
std::string sMessage;        // why the last picked file was refused
bool sChangedSinceStart = false;  // another patch installed
bool sLoadedAccents = true;       // what the loaded overlay was built with

bool readAll(const std::filesystem::path& p, std::vector<u8>& out) {
    std::ifstream in(port::longPath(p), std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), {});
    return !in.bad();
}

std::string sha1Hex(const std::vector<u8>& b) {
    std::string s;
    char two[3];
    for (const u8 v : port::dol::sha1(b.data(), b.size())) {
        std::snprintf(two, sizeof(two), "%02x", v);
        s += two;
    }
    return s;
}

bool samePath(const char* a, const char* b) {  // disc paths: case-insensitive, leading '/' optional
    if (*a == '/') ++a;
    if (*b == '/') ++b;
    return SDL_strcasecmp(a, b) == 0;
}

void SDLCALL onPicked(void*, const char* const* files, int) {
    std::lock_guard lk(sPickM);
    if (!files) {
        const char* e = SDL_GetError();
        sPickError = std::string("The file dialog could not be opened") + (e && *e ? std::string(": ") + e : "") +
                     ". Start the program with --translation <file> instead.";
    } else if (files[0]) {
        sPicked = files[0];
    }
}

void wrapped(const ImVec4& color, const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

// The controls shared by the setup screen and the F1 menu.
void controls() {
    auto& inst = port::install();
    {
        std::optional<std::string> picked;
        {
            std::lock_guard lk(sPickM);
            picked.swap(sPicked);
            if (!sPickError.empty()) sMessage = std::exchange(sPickError, {});
        }
        if (picked) sMessage = install(*picked);
    }
    if (!inst.translationName.empty()) {
        bool on = inst.translationOn;
        const std::string label = inst.translationName + "###translation";
        if (menu::Checkbox(label.c_str(), &on)) {
            inst.translationOn = on;
            port::saveInstall();
        }
        ImGui::SetItemTooltip("On: the USA game with this translation. Off: the game's own English text.\n"
                              "Saves are shared between the two.");
        if (inst.translationName == kKnown[0].name) {
            ImGui::Indent();
            ImGui::BeginDisabled(!inst.translationOn);
            if (menu::Checkbox("Accented letters", &inst.translationAccents)) port::saveInstall();
            ImGui::SetItemTooltip("The translation's texts have no accents, as the game's font has none. On: this\n"
                                  "port draws the missing letters and adds them to the texts. Off: the translation\n"
                                  "exactly as its team made it.");
            ImGui::EndDisabled();
            ImGui::Unindent();
        }
    }
    if (menu::Button("Choose patch file (.xdelta)...")) {
        static const SDL_DialogFileFilter filters[] = {{"xdelta patches", "xdelta;xdelta3;vcdiff"}, {"All files", "*"}};
        SDL_ShowOpenFileDialog(&onPicked, nullptr, aurora_get_window(), filters, 2, nullptr, false);
    }
    ImGui::SetItemTooltip("The translation team's .xdelta file (unpack the .zip/.rar first). It is applied to a\n"
                          "copy of the files of your own USA disc; the disc image itself is never changed.");
    if (!inst.translationName.empty()) {
        ImGui::SameLine();
        if (menu::Button("Remove translation")) remove();
    }
    ImGui::SameLine();
    if (menu::Button("Open the PT-BR translation's page")) SDL_OpenURL(kPtBrPage);
    ImGui::SetItemTooltip("%s", kPtBrPage);
    if (!sMessage.empty()) wrapped(ImVec4(1.0f, 0.75f, 0.4f, 1), sMessage.c_str());
}

void credit() {
    wrapped(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled),
            "Português (Brasil): fan translation by JumpmanClub Brasil. Get the patch from their page; "
            "it is not included with this port. The accented letters are an addition of this port.");
}

}  // namespace

std::filesystem::path patchFile() { return port::translationDir() / "patch.xdelta"; }
std::filesystem::path overlayDir() { return port::translationDir() / "overlay"; }

std::string install(const std::string& utf8Path) {
    const std::filesystem::path from(std::u8string(utf8Path.begin(), utf8Path.end()));
    std::error_code ec;
    const auto size = std::filesystem::file_size(port::longPath(from), ec);
    std::vector<u8> bytes;
    if (!ec && size > kMaxPatch) return "That file is too large to be a translation patch.";
    if (ec || !readAll(from, bytes)) return "The patch file could not be read.";
    const std::string sha = sha1Hex(bytes);
    auto& inst = port::install();
    const auto name8 = from.filename().u8string();
    std::string name(name8.begin(), name8.end());
    for (char& c : name)
        if (static_cast<unsigned char>(c) < 0x20) c = ' ';
    for (const Known& k : kKnown)
        if (sha == k.sha1) name = k.name;
    try {
        const port::vcdiff::Patch check(bytes);  // every window header
        if (check.targetSize() < 0x2440) return "\"" + name + "\" is not a patch for a disc image.";
    } catch (const port::vcdiff::Error& e) {
        std::string m = "\"" + name + "\" cannot be used: " + e.what() + ".";
        if (e.kind == port::vcdiff::Error::Kind::NotAPatch)
            m += " If you downloaded a .zip or .rar, unpack it and choose the .xdelta file inside.";
        return m;
    } catch (const std::bad_alloc&) {
        return "Not enough memory to read the patch.";
    }
    std::filesystem::create_directories(port::longPath(port::translationDir()), ec);
    const auto tmp = port::translationDir() / "patch.tmp";
    {
        std::ofstream out(port::longPath(tmp), std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
        out.close();
        if (!out) return "The patch could not be copied to the data folder.";
    }
    std::filesystem::rename(port::longPath(tmp), port::longPath(patchFile()), ec);
    if (ec) return "The patch could not be copied to the data folder.";
    inst.translationName = name;
    inst.translationOn = true;
    sChangedSinceStart = true;
    port::saveInstall();
    std::printf("[translation] patch installed: %s (SHA-1 %s)\n", name.c_str(), sha.c_str());
    return {};
}

void remove() {
    auto& inst = port::install();
    inst.translationName.clear();
    inst.translationOn = false;
    sMessage.clear();
    port::saveInstall();
    std::error_code ec;
    std::filesystem::remove(port::longPath(patchFile()), ec);  // (the overlay: at the next start, setup.cpp)
}

void unload() {
    sFiles.clear();
    sData.clear();
}

bool load(const std::string& key) {
    unload();
    std::vector<u8> keyFile, manifest;
    const auto dir = overlayDir();
    if (key.empty() || !readAll(dir / "overlay.key", keyFile) || !readAll(dir / "manifest.txt", manifest)) return false;
    if (std::string(keyFile.begin(), keyFile.end()) != key + "\n" + sha1Hex(manifest) + "\n") return false;
    sChangedSinceStart = false;
    sLoadedAccents = port::install().translationAccents;
    std::istringstream lines(std::string(manifest.begin(), manifest.end()));
    const auto bad = [](const std::string& what) {
        std::printf("[translation] the built translation is damaged (%s): rebuilding it\n", what.c_str());
        unload();
        return false;
    };
    for (std::string line; std::getline(lines, line);) {
        std::istringstream in(line);
        std::string kind;
        in >> kind;
        if (kind == "file") {
            unsigned n = 0;
            size_t size = 0;
            std::string sha;
            File f;
            in >> n >> size >> sha >> std::ws;
            std::getline(in, f.path);
            if (!readAll(dir / "files" / (std::to_string(n) + ".bin"), f.bytes) || f.bytes.size() != size ||
                sha1Hex(f.bytes) != sha)
                return bad(f.path);
            sFiles.push_back(std::move(f));
        } else if (kind == "data") {
            Data d{};
            std::string hex;
            in >> std::hex >> d.addr >> hex;
            for (size_t i = 0; i + 1 < hex.size(); i += 2)
                d.bytes.push_back(u8(std::strtoul(hex.substr(i, 2).c_str(), nullptr, 16)));
            if (d.addr < 0x80003100u || u64(d.addr) + d.bytes.size() > 0x81800000u) return bad("data address");
            sData.push_back(std::move(d));
        } else {
            return bad("manifest");
        }
    }
    std::printf("[translation] %s: %zu translated files, %zu changes to the main.dol's data\n",
                port::install().translationName.c_str(), sFiles.size(), sData.size());
    return true;
}

void setupSection(const char* blocked, const std::string& error) {
    ImGui::Text("Fan translation (USA version)");
    ImGui::SameLine();
    ImGui::TextDisabled("%s", blocked ? blocked : "Optional.");
    ImGui::BeginDisabled(blocked != nullptr);
    controls();
    ImGui::EndDisabled();
    if (!error.empty()) wrapped(ImVec4(1.0f, 0.45f, 0.4f, 1), error.c_str());
    credit();
}

void menuSection() {
    auto& inst = port::install();
    ImGui::SeparatorText("Fan translation (USA version)");
    const char* blocked = inst.staticBuild                         ? "not in the developer build"
                          : !inst.usReady                          ? "needs the USA disc"
                          : inst.running != port::GameVersion::USA ? "only for the USA version; another version is playing"
                                                                   : nullptr;
    if (blocked) ImGui::TextDisabled("(%s)", blocked);
    ImGui::BeginDisabled(blocked != nullptr);
    controls();
    const bool want = inst.translationOn && !inst.translationName.empty();
    if (!blocked && (want != inst.translationActive || (want && (sChangedSinceStart || inst.translationAccents != sLoadedAccents)))) {
        if (menu::Button("Restart now###translation_restart")) {
            port::saveSettings();
            port::relaunch();
        }
        ImGui::SetItemTooltip("The first start with a new patch prepares it (a few seconds).\n"
                              "Unsaved game progress is lost.");
        ImGui::SameLine();
        ImGui::TextDisabled(want ? "to use the translation" : "to go back to English");
    }
    ImGui::EndDisabled();
    credit();
}

void applyMemory() {
    if (!port::install().translationActive) return;
    for (const Data& d : sData) std::memcpy(hostp(d.addr), d.bytes.data(), d.bytes.size());
}

s32 overlayEntry(const char* guestPath) {
    if (!port::install().translationActive || !guestPath) return -1;
    for (size_t i = 0; i < sFiles.size(); i++)
        if (samePath(sFiles[i].path.c_str(), guestPath)) return kEntryBase + s32(i);
    return -1;
}
bool isOverlayEntry(s32 entry) { return entry >= kEntryBase && size_t(entry - kEntryBase) < sFiles.size(); }
u32 overlayLength(s32 entry) { return isOverlayEntry(entry) ? u32(sFiles[size_t(entry - kEntryBase)].bytes.size()) : 0; }
s32 overlayRead(s32 entry, void* dst, s32 length, s32 offset) {
    if (!isOverlayEntry(entry) || offset < 0 || length < 0) return -1;
    const std::vector<u8>& b = sFiles[size_t(entry - kEntryBase)].bytes;
    if (size_t(offset) > b.size()) return -1;
    const size_t n = std::min(size_t(length), b.size() - size_t(offset));
    std::memcpy(dst, b.data() + offset, n);
    // Disc reads are padded to 32 bytes: zeroes past the end.
    if (n < size_t(length)) std::memset(static_cast<u8*>(dst) + n, 0, size_t(length) - n);
    return s32(n);
}

}  // namespace recomp::translation
