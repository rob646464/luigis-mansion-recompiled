#include "recomp/mods.h"

#include "port/dol.h"
#include "port/mods.h"
#include "port/settings.h"
#include "recomp/menu.h"
#include "recomp/runtime.h"
#include "recomp/ui_scale.h"

#include <aurora/aurora.h>
#include <imgui.h>
#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#endif

namespace recomp::mods {
namespace {

namespace pm = port::mods;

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
bool sCode = false, sText = false;
std::string sLoadedChoice;  // choice() the running game was started with

// The menu.
std::mutex sPickM;
std::optional<std::string> sPicked;
std::string sPickError;
std::string sMessage;  // why the last picked file was refused
bool sListChanged = true;  // sChoice and sConflicts must be worked out again
std::string sChoice;
std::vector<pm::Conflict> sConflicts;
std::set<std::string> sCodeMods;  // ids of those known to change the game's code
port::GameVersion sShownFor = port::GameVersion::USA;
std::string sFailed;  // names of the mods switched off at this start

const ImVec4 kRed(1.0f, 0.45f, 0.4f, 1), kYellow(1.0f, 0.75f, 0.4f, 1);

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

// Which mods the player wants for a version, in which order: differs = a restart is needed.
std::string choice(port::GameVersion v) {
    std::string s;
    for (const auto& m : pm::list())
        if (m.active(v)) s += m.fingerprint + (m.accentsOffered && m.accents ? "a " : " ");
    return s;
}

void SDLCALL onPicked(void*, const char* const* files, int) {
    std::lock_guard lk(sPickM);
    if (!files) {
        const char* e = SDL_GetError();
        sPickError = std::string("The file dialog could not be opened") + (e && *e ? std::string(": ") + e : "") +
                     ". Copy the mod into the mods folder instead and press Refresh.";
    } else if (files[0]) {
        sPicked = files[0];
    }
}

void openFolder() {
    std::error_code ec;
    const auto dir = pm::dir();
    std::filesystem::create_directories(port::longPath(dir), ec);
#ifdef _WIN32
    ShellExecuteW(nullptr, L"open", port::plainPath(dir).wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
    std::string url = "file://";
    for (const char c : port::displayPath(dir)) {
        char hex[4];
        std::snprintf(hex, sizeof(hex), "%%%02X", static_cast<unsigned char>(c));
        url += SDL_isalnum(static_cast<unsigned char>(c)) || std::strchr("/-_.~", c) ? std::string(1, c) : std::string(hex);
    }
    SDL_OpenURL(url.c_str());
#endif
}

void wrapped(const ImVec4& color, const std::string& text) {
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
}

void changed() {
    pm::save();
    sListChanged = true;
}

// The details under a mod's name.
void details(pm::Mod& m, port::GameVersion v, bool usable) {
    std::string by = m.version.empty() ? std::string() : "version " + m.version;
    if (!m.author.empty()) by += (by.empty() ? "by " : ", by ") + m.author;
    if (!by.empty()) ImGui::TextDisabled("%s", by.c_str());
    if (!m.description.empty()) wrapped(ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), m.description);
    if (!m.problem.empty()) wrapped(kRed, m.problem);
    else if (!usable) ImGui::TextDisabled("For the %s version; %s is playing.", pm::gamesText(m.games).c_str(),
                                          v == port::GameVersion::USA ? "the USA version" : v == port::GameVersion::PAL ? "the European version" : "the Japanese version");
    if (!m.error.empty()) wrapped(kRed, "Switched off: " + m.error);
    if (sCodeMods.count(m.id)) wrapped(kYellow, "Changes the game's code (experimental).");
    if (m.texturePack && m.problem.empty())
        wrapped(kYellow, "It also holds replacement textures: copy those into the texture pack folder (Visuals > Texture packs).");
    if (m.accentsOffered) {
        ImGui::BeginDisabled(!usable || !m.on);
        if (menu::Checkbox("Accented letters", &m.accents)) changed();
        ImGui::SetItemTooltip("The translation's texts have no accents, as the game's font has none. On: this\n"
                              "port draws the missing letters and adds them to the texts (an addition of this\n"
                              "port). Off: the translation exactly as its team made it.");
        ImGui::EndDisabled();
    }
    if (!m.link.empty()) {
        ImGui::TextWrapped("%s", m.link.c_str());
        if (menu::SmallButton("Open page")) SDL_OpenURL(m.link.c_str());  // (http/https only: port/mods.cpp)
        ImGui::SetItemTooltip("Opens the address above in your browser.");
    }
}

// The list and its buttons, shared by the setup screen and the F1 menu.
void controls(port::GameVersion v) {
    static bool sScanned = false;
    if (!sScanned) {  // (the setup screen scans before it decides what to build)
        sScanned = true;
        if (pm::list().empty()) pm::scan();
    }
    {
        std::optional<std::string> picked;
        {
            std::lock_guard lk(sPickM);
            picked.swap(sPicked);
            if (!sPickError.empty()) sMessage = std::exchange(sPickError, {});
        }
        if (picked) {
            sMessage = pm::add(*picked);
            sListChanged = true;
        }
    }
    if (menu::Button("Add mod...")) {
        static const SDL_DialogFileFilter filters[] = {{"Mods", "zip;xdelta;xdelta3;vcdiff"}, {"All files", "*"}};
        SDL_ShowOpenFileDialog(&onPicked, nullptr, aurora_get_window(), filters, 2, nullptr, false);
    }
    ImGui::SetItemTooltip("A .zip mod or an .xdelta patch: it is copied into the mods folder and switched on.\n"
                          "Your disc image is never changed.");
    ImGui::SameLine();
    if (menu::Button("Open mods folder")) openFolder();
    ImGui::SetItemTooltip("%s\nEach folder, .zip or .xdelta in it is one mod. Delete it there to remove a mod.",
                          port::displayPath(pm::dir()).c_str());
    ImGui::SameLine();
    if (menu::Button("Refresh###mods_refresh")) {
        pm::scan();
        sMessage.clear();
        sListChanged = true;
    }
    ImGui::SetItemTooltip("Looks into the mods folder again.");
    if (!sMessage.empty()) wrapped(kYellow, sMessage);

    auto& mods = pm::list();
    if (mods.empty()) {
        ImGui::TextDisabled("No mods yet.");
        return;
    }
    int from = -1, to = -1;
    if (ImGui::BeginTable("mods", 3, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("On");
        ImGui::TableSetupColumn("Mod", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Order");
        ImGui::TableHeadersRow();
        for (int i = 0; i < int(mods.size()); i++) {
            pm::Mod& m = mods[size_t(i)];
            const bool usable = m.usable() && m.fits(v);
            ImGui::PushID(m.id.c_str());
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(!usable);
            bool on = m.on && usable;
            if (menu::Checkbox(("##on " + m.name).c_str(), &on)) {
                m.on = on;
                m.error.clear();
                changed();
            }
            ImGui::EndDisabled();
            ImGui::TableNextColumn();
            if (usable) ImGui::TextUnformatted(m.name.c_str());
            else ImGui::TextDisabled("%s", m.name.c_str());
            ImGui::SetItemTooltip("%s", port::displayPath(m.where).c_str());
            details(m, v, usable);
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(i == 0);
            if (ImGui::ArrowButton("##up", ImGuiDir_Up)) from = i, to = i - 1;
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(i + 1 == int(mods.size()));
            if (ImGui::ArrowButton("##down", ImGuiDir_Down)) from = i, to = i + 1;
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (from >= 0) {
        std::swap(mods[size_t(from)], mods[size_t(to)]);
        changed();
    }
    if (sListChanged || sShownFor != v) {
        sListChanged = false;
        sShownFor = v;
        sChoice = choice(v);
        sConflicts = pm::conflicts(mods, v);
        sCodeMods.clear();
        for (const auto& m : mods) {
            const auto t = pm::touched(m, v);
            if (std::find(t.begin(), t.end(), "code") != t.end()) sCodeMods.insert(m.id);
        }
    }
    if (mods.size() > 1) ImGui::TextDisabled("Where two mods change the same thing, the upper one wins.");
    if (!sConflicts.empty()) {
        menu::openTreesForCheck();
        const std::string title = std::to_string(sConflicts.size()) + (sConflicts.size() == 1 ? " conflict" : " conflicts") + "###conflicts";
        if (ImGui::TreeNodeEx(title.c_str(), sConflicts.size() <= 5 ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
            size_t shown = 0;
            for (const auto& c : sConflicts) {
                if (++shown > 200) {
                    ImGui::TextDisabled("... and %zu more", sConflicts.size() - 200);
                    break;
                }
                std::string text = c.what + ": from \"" + c.winner + "\", not from ";
                for (size_t i = 0; i < c.losers.size(); i++) text += (i ? ", \"" : "\"") + c.losers[i] + "\"";
                ImGui::TextWrapped("%s", text.c_str());
            }
            ImGui::TreePop();
        }
    }
}

}  // namespace

std::filesystem::path overlayDir() { return pm::cacheDir() / "overlay"; }

void unload() {
    sFiles.clear();
    sData.clear();
    sCode = sText = false;
    sLoadedChoice.clear();
}

bool load(const std::string& key) {
    unload();
    std::vector<u8> keyFile, manifest;
    const auto dir = overlayDir();
    if (key.empty() || !readAll(dir / "overlay.key", keyFile) || !readAll(dir / "manifest.txt", manifest)) return false;
    if (std::string(keyFile.begin(), keyFile.end()) != key + "\n" + sha1Hex(manifest) + "\n") return false;
    std::istringstream lines(std::string(manifest.begin(), manifest.end()));
    const auto bad = [](const std::string& what) {
        std::printf("[mods] the prepared files are damaged (%s): preparing them again\n", what.c_str());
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
        } else if (kind == "text") {
            sText = true;
        } else if (kind == "code") {
            sCode = true;
        } else {
            return bad("manifest");
        }
    }
    std::printf("[mods] %zu changed files, %zu changes to the main.dol%s\n", sFiles.size(), sData.size(),
                sCode ? ", changed game code" : "");
    return true;
}

bool codeChanged() { return sCode; }
bool textChanged() { return port::install().modsActive && sText; }

void setupSection(port::GameVersion base) {
    ImGui::Text("Mods");
    ImGui::SameLine();
    ImGui::TextDisabled("Optional. They can also be changed later in the F1 menu.");
    controls(base);
}

void menuTab() {
    const auto& inst = port::install();
    if (inst.staticBuild) {
        ImGui::TextDisabled("Not in the developer build.");
        return;
    }
    ImGui::TextWrapped("Mods replace files of the game: translations, textures, sounds, texts. They apply after a restart and "
                       "share your saves.");
    // (above the list: in sight however long that is)
    if (!sListChanged && sChoice != sLoadedChoice) {
        if (menu::Button("Restart now###mods_restart")) {
            port::saveSettings();
            port::relaunch();
        }
        ImGui::SetItemTooltip("Saves the settings and restarts. The first start with other mods prepares them\n"
                              "(a few seconds). Unsaved game progress is lost.");
        ImGui::SameLine();
        ImGui::TextColored(kYellow, "to apply the changes");
    }
    controls(inst.running);
}

void noteFailure(const std::string& name) { sFailed += (sFailed.empty() ? "" : ", ") + name; }

void drawNotice() {
    static double sShownAt = -1.0;
    if (sFailed.empty() || menu::isOpen()) return;
    const double now = ImGui::GetTime();
    if (sShownAt < 0.0) sShownAt = now;
    const double age = now - sShownAt;
    constexpr double kShow = 15.0;
    if (age > kShow) return;
    const float s = ui::scale();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + 16.0f * s, vp->WorkPos.y + 16.0f * s), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.8f);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, age > kShow - 1.0 ? float(kShow - age) : 1.0f);
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                                        ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing |
                                        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove;
    if (ImGui::Begin("##mods_notice", nullptr, kFlags)) {
        ImGui::Text("Playing without a mod that did not work: %s", sFailed.c_str());
        ImGui::TextDisabled("F1 > Mods says why");
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

void applyMemory() {
    if (!port::install().modsActive) return;
    sLoadedChoice = choice(port::install().running);
    for (const Data& d : sData) std::memcpy(hostp(d.addr), d.bytes.data(), d.bytes.size());
}

s32 overlayEntry(const char* guestPath) {
    if (!port::install().modsActive || !guestPath) return -1;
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

}  // namespace recomp::mods
