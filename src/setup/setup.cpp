// First-run setup screen and pipeline (docs/SETUP.md).
#include "setup/setup.h"

#include "port/crash_handler.h"
#include "port/dol.h"
#include "recomp/precache.h"
#include "recomp/translation.h"
#include "recomp/ui_scale.h"
#include "setup/disc.h"
#include "setup/disc_check.h"
#include "setup/hm_overlay.h"
#include "setup/module_builder.h"
#include "setup/translation_build.h"

#include <aurora/aurora.h>
#include <aurora/event.h>
#include <imgui.h>
#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace setup {
namespace {

using port::GameVersion;

constexpr const char* kOverlayFormat = "hidden-mansion-overlay 3";  // 2: + usa/ (reverse), 3: lab menu choice (event08)

struct Slot {
    std::string path;     // UTF-8
    bool valid = false;
    GameVersion version = GameVersion::USA;
    std::string message;  // validation result
    std::optional<DiscCheck> check;  // disc image check (disc_check.h); empty until it ran
};

// The disc image check of one slot, on a worker thread (reads the whole image once).
struct CheckJob {
    int slot = 0;
    std::string path;
    GameVersion version = GameVersion::USA;
    std::atomic<float> fraction{0.0f};
    std::atomic<bool> done{false}, cancel{false};
    std::optional<DiscCheck> result;  // written before done
    double seconds = 0.0;
    std::thread thread;
    ~CheckJob() {
        cancel = true;
        if (thread.joinable()) thread.join();
    }
};

void logCheck(const Slot& s) {
    if (s.check)
        std::printf("[disc] %s image check: %s\n", s.version == GameVersion::PAL ? "European" : "USA",
                    s.check->summary(8).c_str());
}

// State shared with the worker thread.
struct Job {
    std::mutex m;
    std::string stage;
    float fraction = 0.0f;
    bool done = false, ok = false;
    bool translationFailed = false;  // the fan translation is what failed: the game runs without it
    std::string error;
    std::atomic<bool> cancel{false};
    std::thread thread;
    ~Job() {
        cancel = true;
        if (thread.joinable()) thread.join();
    }
};

// Results of the file dialogs (SDL may call back on another thread).
std::mutex sPickM;
// Slots are indexed by GameVersion: 0 USA, 1 Europe, 2 Japan.
constexpr int kSlots = port::kGameVersions;
std::optional<std::string> sPicked[kSlots];
std::string sDialogError;  // the file dialog could not open (Linux: no xdg-desktop-portal/zenity)

std::string readText(const std::filesystem::path& p) {
    std::ifstream in(port::longPath(p), std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

std::string overlayKey(const Disc& us, const Disc& pal) {
    const std::string text = std::string(kOverlayFormat) + "\n" + us.dolSha1() + "\n" + pal.dolSha1();
    const auto d = port::dol::sha1(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
    return hex(d.data(), d.size());
}

bool overlayUpToDate(const Disc& us, const Disc& pal) {
    return readText(port::hiddenMansionOverlayDir() / "overlay.key") == overlayKey(us, pal);
}

// Per-version mansions (docs/VERSION_DIFFERENCES.md): <overlay>/versions, for 2+ discs.
constexpr const char* kVersionsFormat = "versions-overlay 1";
std::string versionsKey(const std::vector<const Disc*>& discs) {
    std::string text = kVersionsFormat;
    for (const Disc* d : discs) text += std::string("\n") + port::gameId(d->version()) + " " + d->dolSha1();
    const auto d = port::dol::sha1(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
    return hex(d.data(), d.size());
}
std::filesystem::path versionsDir() { return port::hiddenMansionOverlayDir() / "versions"; }

// Fan translation (recomp/translation.h): the patch, the USA disc and, for its Hidden Mansion
// overlays, the other installed discs. "" without a patch.
constexpr const char* kTranslationFormat = "translation-overlay 1";
std::string translationKey(const std::vector<const Disc*>& discs) {
    const std::string patch = readText(recomp::translation::patchFile());
    if (patch.empty()) return {};
    const auto p = port::dol::sha1(reinterpret_cast<const std::uint8_t*>(patch.data()), patch.size());
    const std::string text = std::string(kTranslationFormat) + "\n" + kOverlayFormat + "\n" + versionsKey(discs) + "\n" +
                             hex(p.data(), p.size()) + (port::install().translationAccents ? " accents" : "");
    const auto d = port::dol::sha1(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
    return hex(d.data(), d.size());
}
bool translationWanted(const Slot slots[kSlots], GameVersion base) {
    const auto& inst = port::install();
    return inst.translationOn && !inst.translationName.empty() && slots[0].valid && base == GameVersion::USA;
}

void validate(Slot& s, GameVersion expected) {
    s.valid = false;
    s.message.clear();
    if (s.path.empty()) return;
    GameVersion v{};
    std::string err;
    if (!probeDisc(s.path, v, err)) {
        s.message = err;
        return;
    }
    if (v != expected) {
        s.message = std::string("This is the ") +
                    (v == GameVersion::PAL ? "European" : v == GameVersion::JPN ? "Japanese" : "USA") +
                    " disc; put it in its own slot.";
        return;
    }
    s.valid = true;
    s.version = v;
    s.message = v == GameVersion::PAL   ? "Luigi's Mansion (Europe, GLMP01)"
                : v == GameVersion::JPN ? "Luigi's Mansion (Japan, GLMJ01)"
                                        : "Luigi's Mansion (USA, GLME01)";
    if (!discCheckEnabled()) s.check = DiscCheck{};
    else if ((s.check = cachedDiscCheck(s.path, v))) logCheck(s);
}

struct Plan {
    std::vector<GameVersion> modules;  // modules to (re)build
    bool overlay = false;               // PAL Hidden Mansion overlay to (re)build
    bool versions = false;              // per-version mansions overlay to (re)build (2+ discs)
    bool translation = false;           // fan translation overlay to (re)build
    bool empty() const { return modules.empty() && !overlay && !versions && !translation; }
};

Plan makePlan(const Slot slots[kSlots], GameVersion base) {
    Plan p;
    std::unique_ptr<Disc> discs[kSlots];
    for (int i = 0; i < kSlots; i++) {
        if (!slots[i].valid) continue;
        discs[i] = std::make_unique<Disc>();
        std::string err;
        if (!discs[i]->open(slots[i].path, err)) {
            discs[i].reset();
            continue;
        }
        if (!moduleUpToDate(*discs[i])) p.modules.push_back(discs[i]->version());
    }
    if (discs[0] && discs[1] && !overlayUpToDate(*discs[0], *discs[1])) p.overlay = true;
    std::vector<const Disc*> have;
    for (const auto& d : discs)
        if (d) have.push_back(d.get());
    // (The Hidden Mansion overlay build replaces the whole folder, versions/ included.)
    if (have.size() >= 2 && (p.overlay || readText(versionsDir() / "versions.key") != versionsKey(have))) p.versions = true;
    // (load() also checks every file of the translation, and keeps it in memory for the game.)
    if (discs[0] && translationWanted(slots, base)) p.translation = !recomp::translation::load(translationKey(have));
    return p;
}

void startJob(Job& job, const Slot slots[kSlots], const Plan& plan) {
    std::array<std::string, kSlots> paths;
    for (int i = 0; i < kSlots; i++) paths[i] = slots[i].valid ? slots[i].path : "";
    job.thread = std::thread([&job, paths, plan] {
        auto set = [&](const std::string& stage, float f) {
            std::lock_guard lk(job.m);
            job.stage = stage;
            job.fraction = f;
        };
        auto fail = [&](const std::string& e) {
            std::lock_guard lk(job.m);
            job.error = e;
            job.done = true;
        };
        const float steps = float(plan.modules.size() + (plan.overlay ? 1 : 0) + (plan.versions ? 1 : 0) + (plan.translation ? 1 : 0));
        float step = 0.0f;
        for (GameVersion v : plan.modules) {
            const int i = int(v);
            const char* name = port::regionName(v);
            set(std::string("Reading the ") + name + " disc", step / steps);
            Disc disc;
            std::string err;
            if (!disc.open(paths[i], err)) return fail(err);
            Progress pr;
            pr.cancel = &job.cancel;
            pr.report = [&](const std::string& s, float f) { set(std::string(name) + ": " + s, (step + f) / steps); };
            if (!buildModule(disc, pr, err)) return fail(err);
            step += 1.0f;
        }
        if (plan.overlay) {
            set("Building the European Hidden Mansion data", step / steps);
            Disc us, pal;
            std::string err;
            if (!us.open(paths[0], err) || !pal.open(paths[1], err)) return fail(err);
            const auto dir = port::hiddenMansionOverlayDir();
            if (!buildHiddenMansionOverlay(us, pal, dir, err)) return fail(err);
            std::ofstream(port::longPath(dir / "overlay.key"), std::ios::binary) << overlayKey(us, pal);
            step += 1.0f;
        }
        if (plan.versions) {
            set("Building the per-version mansion data", step / steps);
            std::vector<std::unique_ptr<Disc>> open;
            std::vector<const Disc*> list;
            for (const std::string& path : paths) {
                if (path.empty()) continue;
                auto d = std::make_unique<Disc>();
                std::string err;
                if (!d->open(path, err)) return fail(err);
                list.push_back(d.get());
                open.push_back(std::move(d));
            }
            std::string err;
            if (!buildVersionsOverlay(list, versionsDir(), err)) return fail(err);
            std::ofstream(port::longPath(versionsDir() / "versions.key"), std::ios::binary) << versionsKey(list);
            step += 1.0f;
        }
        if (plan.translation) {
            const std::string stage = "Preparing the fan translation";
            set(stage, step / steps);
            const auto failTranslation = [&](const std::string& e) {
                job.translationFailed = !job.cancel;
                fail(e);
            };
            std::unique_ptr<Disc> discs[kSlots];
            std::vector<const Disc*> list;
            std::string err;
            for (int i = 0; i < kSlots; i++) {
                if (paths[i].empty()) continue;
                discs[i] = std::make_unique<Disc>();
                if (!discs[i]->open(paths[i], err)) return fail(err);
                list.push_back(discs[i].get());
            }
            const std::string key = translationKey(list);
            const auto dir = recomp::translation::overlayDir();
            if (!buildTranslation(*discs[0], dir, job.cancel, [&](float f) { set(stage, (step + 0.9f * f) / steps); }, err))
                return failTranslation(err);
            // The Hidden Mansion overlays again, from the translated USA disc (its files win over
            // the translation's: hle_dvd.cpp).
            const auto hm = dir / "hidden_mansion";
            if (discs[1] && !buildHiddenMansionOverlay(*discs[0], *discs[1], hm, err)) return failTranslation(err);
            if (list.size() >= 2 && !buildVersionsOverlay(list, hm / "versions", err)) return failTranslation(err);
            const std::string manifest = readText(dir / "manifest.txt");
            const auto d = port::dol::sha1(reinterpret_cast<const std::uint8_t*>(manifest.data()), manifest.size());
            std::ofstream(port::longPath(dir / "overlay.key"), std::ios::binary) << key << "\n" << hex(d.data(), d.size()) << "\n";
            if (!recomp::translation::load(key)) return failTranslation("The translated files could not be written to the data folder.");
        }
        std::lock_guard lk(job.m);
        job.stage = "Done";
        job.fraction = 1.0f;
        job.ok = true;
        job.done = true;
    });
}

void SDLCALL onPicked(void* userdata, const char* const* files, int) {
    const int slot = int(reinterpret_cast<intptr_t>(userdata));
    std::lock_guard lk(sPickM);
    if (!files) {  // error (cancel is an empty list)
        const char* e = SDL_GetError();
        sDialogError = std::string("The file dialog could not be opened") + (e && *e ? std::string(": ") + e : "") +
                       ". Type or paste the path of the disc image instead.";
        return;
    }
    if (!files[0]) return;  // cancelled
    sPicked[slot] = files[0];
}

void browse(int slot, const std::string& current) {
    static const SDL_DialogFileFilter filters[] = {
        {"GameCube disc images", "iso;gcm;rvz;gcz;ciso;wia;wbfs;nfs;tgc"},
        {"All files", "*"},
    };
    const size_t slash = current.find_last_of("/\\");
    const std::string dir = slash == std::string::npos ? std::string() : current.substr(0, slash + 1);
    SDL_ShowOpenFileDialog(&onPicked, reinterpret_cast<void*>(intptr_t(slot)), aurora_get_window(), filters, 2,
                           dir.empty() ? nullptr : dir.c_str(), false);
}

enum class Screen { Pick, Checking, Working, Shaders, Failed };

}  // namespace

bool run(const Options& opts, LaunchInfo& launch) {
    recomp::ui::install(recomp::ui::Context::Setup);
    port::loadInstall();
    auto& inst = port::install();
    Slot slots[kSlots];
    slots[0].path = !opts.usDisc.empty() ? opts.usDisc : inst.usDisc;
    slots[1].path = !opts.palDisc.empty() ? opts.palDisc : inst.palDisc;
    slots[2].path = !opts.jpnDisc.empty() ? opts.jpnDisc : inst.jpnDisc;
    for (int i = 0; i < kSlots; i++) validate(slots[i], GameVersion(i));
    GameVersion base = inst.base;
    auto anyValid = [&] {
        for (const Slot& s : slots)
            if (s.valid) return true;
        return false;
    };
    auto validCount = [&] {
        int n = 0;
        for (const Slot& s : slots) n += s.valid;
        return n;
    };

    // The base must be an installed disc: else the first valid one (USA, Europe, Japan).
    auto chooseBase = [&] {
        if (slots[int(base)].valid) return;
        for (int i = 0; i < kSlots; i++)
            if (slots[i].valid) {
                base = GameVersion(i);
                return;
            }
    };
    chooseBase();

    std::string translationError;
    if (!opts.translation.empty()) {
        const std::string before = readText(recomp::translation::patchFile());
        if (before.empty() || before != readText(std::filesystem::path(std::u8string(opts.translation.begin(), opts.translation.end()))))
            translationError = recomp::translation::install(opts.translation);
        if (!translationError.empty()) std::printf("[translation] patch refused: %s\n", translationError.c_str());
    }
    if (inst.translationName.empty()) {  // removed in the F1 menu (the game was still using it)
        std::error_code ec;
        std::filesystem::remove_all(port::longPath(recomp::translation::overlayDir()), ec);
    }

    // Nothing to ask: the configured discs are all readable and the base is available.
    bool showUi = opts.forceUi || opts.autoStart || !anyValid() || !translationError.empty();
    for (const Slot& s : slots) showUi |= !s.path.empty() && !s.valid;
    Screen screen = Screen::Pick;
    std::unique_ptr<Job> job;
    Plan plan;
    bool started = false;

    auto begin = [&] {
        // Playing with an image the check warned about: not asked again for this image.
        for (int i = 0; i < 2; i++) {
            if (slots[i].valid && slots[i].check && !slots[i].check->ok() && !slots[i].check->accepted) {
                slots[i].check->accepted = true;
                saveDiscCheck(slots[i].path, slots[i].version, *slots[i].check);
            }
        }
        inst.usDisc = slots[0].valid ? slots[0].path : "";
        inst.palDisc = slots[1].valid ? slots[1].path : "";
        inst.jpnDisc = slots[2].valid ? slots[2].path : "";
        inst.base = base;
        port::saveInstall();
        translationError.clear();
        plan = makePlan(slots, base);
        job = std::make_unique<Job>();
        if (!plan.empty()) startJob(*job, slots, plan);
        else job->done = job->ok = true;
        screen = Screen::Working;
        started = true;
    };
    // Begin once every disc image is checked: at once when there is nothing to ask (or
    // --setup-auto), unless the check finds a damaged or modified image the user has not
    // chosen to play anyway: then the setup screen shows what differs (disc_check.h).
    bool wantBegin = !showUi || (opts.autoStart && anyValid());
    std::unique_ptr<CheckJob> check;
    auto pendingCheck = [&]() -> int {
        for (int i = 0; i < int(std::size(slots)); i++)
            if (slots[i].valid && !slots[i].check) return i;
        return -1;
    };
    auto warned = [&] {
        for (const Slot& s : slots)
            if (s.valid && s.check && !s.check->ok() && !s.check->accepted) return true;
        return false;
    };
    if (wantBegin && pendingCheck() >= 0) screen = Screen::Checking;

    port::setPhase("setup");
    bool finished = false;
    int framesDrawn = 0;  // the background precache is queued by the first frame (Aurora patch 0013)
    while (!finished) {
        port::heartbeat();
        for (const AuroraEvent* ev = aurora_update(); ev && ev->type != AURORA_NONE; ++ev) {
            if (ev->type == AURORA_EXIT) return false;
            if (ev->type == AURORA_PAUSED) port::setPhase(nullptr);  // waits for the window: not a hang
            if (ev->type == AURORA_UNPAUSED) port::setPhase("setup");
        }
        {
            std::lock_guard lk(sPickM);
            for (int i = 0; i < kSlots; i++) {
                if (sPicked[i]) {
                    slots[i].path = *sPicked[i];
                    sPicked[i].reset();
                    validate(slots[i], GameVersion(i));
                    if (slots[i].valid && validCount() == 1) base = slots[i].version;
                    chooseBase();
                }
            }
        }
        if (check && check->done) {
            Slot& s = slots[check->slot];
            if (check->result && s.valid && s.path == check->path) {
                s.check = check->result;
                saveDiscCheck(s.path, s.version, *s.check);
                logCheck(s);
                std::printf("[disc] (image read in %.1f s; cached until the file changes)\n", check->seconds);
            }
            check.reset();
        }
        if (!check && (screen == Screen::Pick || screen == Screen::Checking)) {
            if (const int i = pendingCheck(); i >= 0) {
                check = std::make_unique<CheckJob>();
                CheckJob* cj = check.get();
                cj->slot = i;
                cj->path = slots[i].path;
                cj->version = slots[i].version;
                cj->thread = std::thread([cj] {
                    const auto t0 = std::chrono::steady_clock::now();
                    cj->result = checkDiscFiles(cj->path, cj->version, &cj->cancel,
                                                [cj](float f) { cj->fraction = f; });
                    cj->seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                    cj->done = true;
                });
            } else if (screen == Screen::Checking || wantBegin) {
                wantBegin = false;
                if (warned() && !opts.autoStart) {
                    showUi = true;
                    screen = Screen::Pick;
                } else {
                    begin();
                }
            }
        }
        if (job && screen == Screen::Working && framesDrawn > 0) {
            std::lock_guard lk(job->m);
            if (job->done) {
                if (!job->ok) {
                    screen = Screen::Failed;
                    if (job->translationFailed && inst.translationOn) {
                        // The game itself is fine: the next start plays it in English.
                        inst.translationOn = false;
                        port::saveInstall();
                        translationError = job->error;
                        std::printf("[translation] %s\n", job->error.c_str());
                    }
                }
                // Setup was visible (first run, disc change, rebuild after an update): also finish
                // compiling the shaders here, so the first game session runs as smoothly as later
                // ones. Later launches compile whatever is missing in the background (precache.h).
                else if ((showUi || !plan.empty()) && !recomp::precache::progress().finished()) screen = Screen::Shaders;
                else finished = true;
            }
        }
        if (screen == Screen::Shaders && recomp::precache::progress().finished()) finished = true;
        if (finished) break;
        if (!aurora_begin_frame()) continue;

        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->WorkPos);
        ImGui::SetNextWindowSize(vp->WorkSize);
        ImGui::Begin("##setup", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoBringToFrontOnFocus);
        // Menu size (ui_scale.cpp; setup's Auto: 600 lines = 100%), font rasterized at that size.
        const float scale = recomp::ui::scale();
        ImGui::Dummy(ImVec2(0, 12 * scale));
        ImGui::Text("Luigi's Mansion Recompiled");
        ImGui::Separator();
        if (screen == Screen::Pick) {
            ImGui::TextWrapped("This port runs your own copy of Luigi's Mansion. Choose your disc image (ISO or RVZ). "
                               "The game is translated and compiled for this PC once; that takes a minute or two.");
            // Portable mode (docs/SETUP.md): where everything goes, or why it was not possible.
            if (const auto& loc = port::dataLocation(); loc.portable) {
                const auto s = loc.root.u8string();
                ImGui::TextDisabled("Portable mode: everything is stored in %s", std::string(s.begin(), s.end()).c_str());
            } else if (!loc.problem.empty()) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.75f, 0.4f, 1));
                ImGui::TextWrapped("%s", loc.problem.c_str());
                ImGui::PopStyleColor();
            }
            ImGui::Dummy(ImVec2(0, 8 * scale));
            const char* labels[kSlots] = {"USA disc (GLME01)", "Europe disc (GLMP01)", "Japan disc (GLMJ01)"};
            const char* notes[kSlots] = {"", "Playable on its own; with a USA disc it also adds the European Hidden Mansion.",
                                         "Playable on its own (Japanese text, its own Hidden Mansion)."};
            for (int i = 0; i < kSlots; i++) {
                ImGui::PushID(i);
                ImGui::Text("%s", labels[i]);
                ImGui::SameLine();
                if (*notes[i]) ImGui::TextDisabled("%s", notes[i]);
                ImGui::TextWrapped("%s", slots[i].path.empty() ? "(none)" : slots[i].path.c_str());
                if (ImGui::Button("Browse...")) browse(i, slots[i].path);
#ifndef _WIN32
                // Linux: the file dialog needs xdg-desktop-portal (or zenity/kdialog); a typed or
                // pasted path always works (docs/LINUX.md).
                {
                    static char typed[kSlots][1024];
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.6f);
                    const bool enter = ImGui::InputTextWithHint("##path", "or type / paste the path here",
                                                                typed[i], sizeof(typed[i]),
                                                                ImGuiInputTextFlags_EnterReturnsTrue);
                    ImGui::SameLine();
                    if ((ImGui::Button("Use") || enter) && typed[i][0]) {
                        std::string p = typed[i];
                        while (!p.empty() && (p.back() == ' ' || p.back() == '\n')) p.pop_back();
                        if (p.size() >= 2 && (p.front() == '\'' || p.front() == '"') && p.back() == p.front())
                            p = p.substr(1, p.size() - 2);  // pasted from a file manager / shell
                        if (p.rfind("file://", 0) == 0) p = p.substr(7);
                        std::lock_guard lk(sPickM);
                        sPicked[i] = p;
                        typed[i][0] = 0;
                    }
                }
#endif
                if (!slots[i].path.empty()) {
                    ImGui::SameLine();
                    if (ImGui::Button("Remove")) {
                        slots[i] = Slot{};
                        chooseBase();
                    }
                    ImGui::SameLine();
                    if (slots[i].valid) ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.4f, 1), "%s", slots[i].message.c_str());
                    else ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1), "%s", slots[i].message.c_str());
                    if (slots[i].valid && check && check->slot == i) {
                        ImGui::TextDisabled("Checking the disc image... %d%%", int(check->fraction * 100.0f));
                    } else if (slots[i].valid && slots[i].check && !slots[i].check->ok()) {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.75f, 0.4f, 1));
                        ImGui::TextWrapped(
                            "Warning: this disc image is damaged or modified. %s. The game will probably crash "
                            "(for example after START on the title screen). Make a new dump of your disc, or check "
                            "this one in Dolphin (right-click the game > Properties > Verify).",
                            slots[i].check->summary().c_str());
                        ImGui::PopStyleColor();
                    }
                }
                ImGui::Dummy(ImVec2(0, 8 * scale));
                ImGui::PopID();
            }
            {
                std::lock_guard lk(sPickM);
                if (!sDialogError.empty()) {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.75f, 0.4f, 1));
                    ImGui::TextWrapped("%s", sDialogError.c_str());
                    ImGui::PopStyleColor();
                }
            }
            if (validCount() > 1) {
                ImGui::Text("Version to play:");
                const char* names[kSlots] = {"USA", "Europe (50/60 Hz, languages)", "Japan"};
                for (int i = 0; i < kSlots; i++) {
                    if (!slots[i].valid) continue;
                    ImGui::SameLine();
                    if (ImGui::RadioButton(names[i], base == GameVersion(i))) base = GameVersion(i);
                }
                ImGui::TextDisabled("Every installed version is prepared; you can switch later in the F1 menu (Game tab).");
            }
            ImGui::Dummy(ImVec2(0, 8 * scale));
            recomp::translation::setupSection(!slots[0].valid             ? "Needs the USA disc."
                                              : base != GameVersion::USA ? "Only for the USA version; another version is chosen."
                                                                         : nullptr,
                                              translationError);
            ImGui::Dummy(ImVec2(0, 8 * scale));
            ImGui::BeginDisabled(!anyValid() || check || pendingCheck() >= 0);
            if (ImGui::Button(started ? "Continue" : warned() ? "Play anyway" : "Install and play")) begin();
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Quit")) {
                ImGui::End();
                aurora_end_frame();
                return false;
            }
        } else if (screen == Screen::Checking) {
            ImGui::TextWrapped("Checking the disc image. This happens once per disc image.");
            ImGui::Dummy(ImVec2(0, 8 * scale));
            ImGui::ProgressBar(check ? check->fraction.load() : 0.0f, ImVec2(-1, 0));
        } else {
            std::string stage, error;
            float f = 0.0f;
            {
                std::lock_guard lk(job->m);
                stage = job->stage;
                f = job->fraction;
                error = job->error;
            }
            if (screen == Screen::Shaders) {
                const auto pr = recomp::precache::progress();
                ImGui::TextWrapped("Compiling shaders for your graphics card. This happens once (and again after a "
                                   "driver or game update).");
                ImGui::Dummy(ImVec2(0, 8 * scale));
                ImGui::ProgressBar(pr.fraction(), ImVec2(-1, 0));
                ImGui::Text("Compiling shaders: %u / %u", pr.done, pr.total);
                // (No "play now": the game waits for its shaders anyway, precache.h holdGame.)
            } else if (screen == Screen::Working) {
                ImGui::TextWrapped("Preparing the game. This happens once per disc (and again after updates).");
                ImGui::Dummy(ImVec2(0, 8 * scale));
                ImGui::ProgressBar(f, ImVec2(-1, 0));
                ImGui::TextWrapped("%s", stage.c_str());
                ImGui::Dummy(ImVec2(0, 8 * scale));
                if (ImGui::Button("Cancel")) {
                    job.reset();  // joins the worker after it notices
                    screen = Screen::Pick;
                }
            } else {
                ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1), "%s",
                                   translationError.empty() ? "Setup failed" : "Fan translation not installed");
                ImGui::TextWrapped("%s", error.c_str());
                if (!translationError.empty())
                    ImGui::TextWrapped("The translation was switched off; the game can be played in English.");
                ImGui::Dummy(ImVec2(0, 8 * scale));
                if (ImGui::Button("Back")) {
                    job.reset();
                    screen = Screen::Pick;
                }
            }
        }
        ImGui::End();
        aurora_end_frame();
        framesDrawn++;
        // While the game is prepared and the shaders compile (from the first frame on): frames below
        // the refresh rate, as in the game's shader hold (issue #33; precache.h holdFramePause).
        if (screen != Screen::Pick) recomp::precache::holdFramePause(0.0);
    }
    job.reset();

    // Ready: report what is installed and what to launch.
    inst.usReady = slots[0].valid;
    inst.palReady = slots[1].valid;
    inst.jpnReady = slots[2].valid;
    inst.hmOverlayReady = slots[0].valid && slots[1].valid &&
                          std::filesystem::exists(port::longPath(port::hiddenMansionOverlayDir() / "manifest.txt")) &&
                          std::filesystem::exists(port::longPath(port::hiddenMansionOverlayDir() / "usa" / "manifest.txt"));
    inst.running = base;
    inst.translationActive = translationWanted(slots, base);  // (loaded: makePlan or the job)
    launch.version = base;
    launch.disc = slots[int(base)].path;
    launch.module = modulePath(base);
    {
        const Slot& s = slots[base == GameVersion::PAL ? 1 : 0];
        inst.discProblem = s.check && !s.check->ok() ? "the disc image is damaged or modified: " + s.check->summary(6) : "";
    }
    return true;
}

}  // namespace setup
