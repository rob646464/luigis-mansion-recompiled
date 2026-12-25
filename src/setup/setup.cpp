// First-run setup screen and pipeline (docs/SETUP.md).
#include "setup/setup.h"

#include "port/crash_handler.h"
#include "port/dol.h"
#include "port/mods.h"
#include "recomp/mods.h"
#include "recomp/precache.h"
#include "recomp/ui_scale.h"
#include "setup/disc.h"
#include "setup/disc_check.h"
#include "setup/file_lock.h"
#include "setup/hm_overlay.h"
#include "setup/mods_build.h"
#include "setup/module_builder.h"

#include <aurora/aurora.h>
#include <aurora/event.h>
#include <imgui.h>
#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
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
    std::vector<ModsResult::Failure> modFailures;  // mods that could not be used: the game runs without them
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

// Mods (recomp/mods.h): which ones are on, in which order, and everything the result depends on: this
// program (the key of the game module: hooks, version), the discs and the overlays' formats.
constexpr const char* kModsFormat = "mods-overlay 1";
std::filesystem::path modsModuleDir() { return port::mods::cacheDir() / "module"; }
std::filesystem::path modsHiddenMansionDir() { return port::mods::cacheDir() / "hidden_mansion"; }
std::vector<port::mods::Mod> wantedMods(GameVersion base) {
    std::vector<port::mods::Mod> v;
    for (const auto& m : port::mods::list())
        if (m.active(base)) v.push_back(m);
    return v;
}
std::string modsKey(const Disc& base, const std::vector<const Disc*>& discs, const std::vector<port::mods::Mod>& mods) {
    std::string text = std::string(kModsFormat) + "\n" + kOverlayFormat + "\n" + versionsKey(discs) + "\n" + moduleKey(base) + "\n";
    for (const auto& m : mods) text += m.fingerprint + (m.accentsOffered && m.accents ? " accents\n" : "\n");
    const auto d = port::dol::sha1(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
    return hex(d.data(), d.size());
}
// With changed game code: the module compiled from the mods' main.dol is there and current.
bool modsModuleReady(Disc& base) {
    const std::string dol = readText(recomp::mods::overlayDir() / "main.dol");
    if (dol.size() != base.dol().size()) return false;
    base.setDol(std::vector<std::uint8_t>(dol.begin(), dol.end()));
    return moduleUpToDate(base, modsModuleDir());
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
    bool mods = false;                  // files changed by mods to (re)build
    bool empty() const { return modules.empty() && !overlay && !versions && !mods; }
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
        if (!moduleUpToDate(*discs[i], moduleDir(discs[i]->version()))) p.modules.push_back(discs[i]->version());
    }
    if (discs[0] && discs[1] && !overlayUpToDate(*discs[0], *discs[1])) p.overlay = true;
    std::vector<const Disc*> have;
    for (const auto& d : discs)
        if (d) have.push_back(d.get());
    // (The Hidden Mansion overlay build replaces the whole folder, versions/ included.)
    if (have.size() >= 2 && (p.overlay || readText(versionsDir() / "versions.key") != versionsKey(have))) p.versions = true;
    // (load() also checks every changed file, and keeps them in memory for the game.)
    recomp::mods::unload();
    if (Disc* d = discs[int(base)].get())
        if (const auto mods = wantedMods(base); !mods.empty())
            p.mods = !recomp::mods::load(modsKey(*d, have, mods)) || (recomp::mods::codeChanged() && !modsModuleReady(*d));
    return p;
}

// Builds everything the mods that are on give; those that do not work are reported and left out.
// Runs on the worker thread with its own copy of the list. False with a message: no mods at all.
bool buildModsCache(const std::array<std::string, kSlots>& paths, GameVersion base, std::vector<port::mods::Mod> mods,
                    std::atomic<bool>& cancel, const std::function<void(const std::string&, float)>& report,
                    std::vector<ModsResult::Failure>& failures, std::string& error) {
    const auto drop = [&](const std::string& id, const std::string& why) {
        failures.push_back({id, why});
        std::erase_if(mods, [&](const auto& m) { return m.id == id; });
    };
    recomp::mods::unload();
    std::error_code ec;
    std::filesystem::remove(port::longPath(recomp::mods::overlayDir() / "overlay.key"), ec);
    while (!mods.empty()) {
        std::unique_ptr<Disc> discs[kSlots];
        std::vector<const Disc*> list;
        for (int i = 0; i < kSlots; i++) {
            if (paths[i].empty()) continue;
            discs[i] = std::make_unique<Disc>();
            if (!discs[i]->open(paths[i], error)) return false;
            list.push_back(discs[i].get());
        }
        Disc& disc = *discs[int(base)];
        ModsResult result;
        const auto dir = recomp::mods::overlayDir();
        if (!buildMods(disc, mods, dir, cancel, [&](float f) { report("Preparing the mods", 0.6f * f); }, result, error)) return false;
        for (const auto& f : result.failures) drop(f.id, f.message);
        if (mods.empty()) break;
        const std::string key = modsKey(disc, list, mods);  // (before setDol: the key names the retail main.dol)

        // Changed game code: a game module of its own.
        if (!result.dol.empty()) {
            disc.setDol(result.dol);
            if (!moduleUpToDate(disc, modsModuleDir())) {
                Progress pr;
                pr.cancel = &cancel;
                pr.report = [&](const std::string& s, float f) { report("Mods: " + s, 0.6f + 0.35f * f); };
                std::string why;
                if (!buildModule(disc, modsModuleDir(), pr, why)) {
                    if (cancel) return false;
                    for (const auto& id : result.codeMods) drop(id, "Its changes to the game's code could not be compiled: " + why);
                    continue;  // again without them
                }
            }
        }

        // The Hidden Mansion overlays again if they are made from a file a mod changed (they win over
        // the mods' files: hle_dvd.cpp).
        const auto hm = modsHiddenMansionDir();
        std::filesystem::remove_all(port::longPath(hm), ec);
        const bool affected = std::any_of(result.changed.begin(), result.changed.end(), [](const std::string& f) { return isOverlaySource(f); });
        if (affected && list.size() >= 2) {
            report("Preparing the mods", 0.95f);
            std::string why;
            const bool ok = (!discs[0] || !discs[1] || buildHiddenMansionOverlay(*discs[0], *discs[1], hm, why)) &&
                            buildVersionsOverlay(list, hm / "versions", why);
            if (!ok) {  // the unmodded ones stay in use
                std::printf("[mods] the Hidden Mansion data could not be made from the modded files: %s\n", why.c_str());
                std::filesystem::remove_all(port::longPath(hm), ec);
            }
        }
        const std::string manifest = readText(dir / "manifest.txt");
        const auto d = port::dol::sha1(reinterpret_cast<const std::uint8_t*>(manifest.data()), manifest.size());
        std::ofstream(port::longPath(dir / "overlay.key"), std::ios::binary) << key << "\n" << hex(d.data(), d.size()) << "\n";
        if (!recomp::mods::load(key)) {
            error = "The changed files could not be written to the data folder.";
            return false;
        }
        break;
    }
    return true;
}

void startJob(Job& job, const Slot slots[kSlots], const Plan& plan, GameVersion base) {
    std::array<std::string, kSlots> paths;
    for (int i = 0; i < kSlots; i++) paths[i] = slots[i].valid ? slots[i].path : "";
    job.thread = std::thread([&job, paths, plan, base, mods = plan.mods ? wantedMods(base) : std::vector<port::mods::Mod>()] {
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
        const float steps = float(plan.modules.size() + (plan.overlay ? 1 : 0) + (plan.versions ? 1 : 0) + (plan.mods ? 1 : 0));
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
            if (!buildModule(disc, moduleDir(v), pr, err)) return fail(err);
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
        if (plan.mods) {
            std::vector<ModsResult::Failure> failures;
            std::string err;
            if (!buildModsCache(paths, base, mods, job.cancel, [&](const std::string& s, float f) { set(s, (step + f) / steps); },
                                failures, err)) {
                if (job.cancel) return fail("Cancelled.");
                // (Not a reason to keep the player from the game.)
                for (const auto& m : mods) failures.push_back({m.id, err});
                recomp::mods::unload();
            }
            std::lock_guard lk(job.m);
            job.modFailures = std::move(failures);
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
    const std::string stored[kSlots] = {inst.usDisc, inst.palDisc, inst.jpnDisc};
    const std::string given[kSlots] = {opts.usDisc, opts.palDisc, opts.jpnDisc};
    // RecompLauncher passes every disc the player picked, so one it no longer passes was removed.
    const bool onlyGiven = opts.game && port::underLauncher();
    for (int i = 0; i < kSlots; i++) slots[i].path = !given[i].empty() || onlyGiven ? given[i] : stored[i];
    for (int i = 0; i < kSlots; i++) validate(slots[i], GameVersion(i));
    GameVersion base = inst.base;
    // A new --game disc is played; with the same one, the version chosen in F1 > Game stays.
    if (opts.game && given[int(*opts.game)] != stored[int(*opts.game)]) base = *opts.game;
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

    port::mods::scan();
    if (!opts.mod.empty())
        if (const std::string problem = port::mods::add(opts.mod); !problem.empty()) std::printf("[mods] %s\n", problem.c_str());
    // (Without mods nothing of them stays on the disk.)
    if (std::error_code ec; port::mods::list().empty()) std::filesystem::remove_all(port::longPath(port::mods::cacheDir()), ec);

    // Nothing to ask: the configured discs are all readable and the base is available.
    bool showUi = opts.forceUi || opts.autoStart || !anyValid();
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
        plan = makePlan(slots, base);
        job = std::make_unique<Job>();
        if (!plan.empty()) startJob(*job, slots, plan, base);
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
                // (RecompLauncher's Play opens the game: the log and a crash message name the damage.)
                if (warned() && !opts.autoStart && !onlyGiven) {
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
                for (const auto& f : job->modFailures)
                    for (auto& m : port::mods::list())
                        if (m.id == f.id) {
                            m.on = false;
                            m.error = f.message;
                            recomp::mods::noteFailure(m.name);
                        }
                if (plan.mods) {
                    for (auto& m : port::mods::list())  // a patch that fits this disc is for this version
                        if (m.active(base) && !m.patch.empty() && m.games == port::mods::kAnyVersion) m.games = port::mods::versionBit(base);
                    port::mods::save();
                }
                job->modFailures.clear();
                if (!job->ok) screen = Screen::Failed;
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
                     // (a scrollbar when a long list of mods does not fit)
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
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
            recomp::mods::setupSection(base);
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
                ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1), "Setup failed");
                ImGui::TextWrapped("%s", error.c_str());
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
    inst.modsActive = !wantedMods(base).empty();  // (loaded: makePlan or the job)
    inst.modsHiddenMansion = inst.modsActive && std::filesystem::exists(port::longPath(modsHiddenMansionDir()));
    launch.version = base;
    launch.disc = slots[int(base)].path;
    launch.module = inst.modsActive && recomp::mods::codeChanged() ? modulePath(modsModuleDir()) : modulePath(moduleDir(base));
    {
        const Slot& s = slots[base == GameVersion::PAL ? 1 : 0];
        inst.discProblem = s.check && !s.check->ok() ? "the disc image is damaged or modified: " + s.check->summary(6) : "";
    }
    return true;
}

bool sortDiscs(Options& opts, std::string& badId, std::string& error) {
    std::string* const slot[kSlots] = {&opts.usDisc, &opts.palDisc, &opts.jpnDisc};
    bool taken[kSlots] = {};
    for (const DiscArg& d : opts.discs) {
        GameVersion v{};
        badId = d.id;
        if (!probeDisc(d.path, v, error)) return false;
        if (taken[int(v)]) {
            error = std::string("This is the same release (") + port::regionName(v) + ", " + port::gameId(v) +
                    ") as another disc you chose. Choose a disc of another region, or leave this one out.";
            return false;
        }
        taken[int(v)] = true;
        *slot[int(v)] = d.path;
        if (!opts.game) opts.game = v;
    }
    badId.clear();
    return true;
}

int prepare(Options& opts) {
    const auto say = [](float f, std::string text) {
        std::replace(text.begin(), text.end(), '\n', ' ');
        std::printf("progress %.2f %s\n", double(std::clamp(f, 0.0f, 1.0f)), text.c_str());
        std::fflush(stdout);
    };
    const auto fail = [](const std::string& text) {  // the reason is the last line printed
        std::printf("%s\n", text.c_str());
        std::fflush(stdout);
        return 1;
    };
    if (const std::string p = port::installPathProblem(); !p.empty()) return fail(p);
    const std::filesystem::path data = port::dataDir();
    std::string badId, error;
    if (opts.discs.empty()) return fail("--prepare needs your disc image: --game=<path>");
    say(0.0f, "Reading the disc");
    if (!sortDiscs(opts, badId, error)) {
        std::replace(error.begin(), error.end(), '\n', ' ');
        return fail("wrong-input " + badId + " " + error);
    }

    // One run at a time. A run that was cancelled can take a moment to end.
    FileLock lock;
    for (int i = 0; !lock.take(data / "setup.lock"); i++) {
        if (i == 60) return fail("The game is already being set up, or its data folder cannot be written: " + port::displayPath(data));
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    // What a cancelled run left: a half-built module's sources and objects. Its compiler processes
    // can hold some of them open for a moment after the kill.
    for (int i = 0; i < kSlots; i++) {
        const auto left = port::longPath(moduleDir(GameVersion(i)) / "build");
        std::error_code ec;
        for (int tries = 0; tries < 40; tries++) {
            std::filesystem::remove_all(left, ec);
            if (!std::filesystem::exists(left, ec)) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
    }

    Slot slots[kSlots];
    slots[0].path = opts.usDisc;
    slots[1].path = opts.palDisc;
    slots[2].path = opts.jpnDisc;
    for (int i = 0; i < kSlots; i++) {
        validate(slots[i], GameVersion(i));
        if (!slots[i].valid || slots[i].check) continue;
        // The disc image check, here instead of at the first start. A damaged image is reported,
        // not refused, like "Play anyway" on the setup screen.
        slots[i].check = checkDiscFiles(slots[i].path, slots[i].version, nullptr, nullptr);
        if (!slots[i].check) continue;
        saveDiscCheck(slots[i].path, slots[i].version, *slots[i].check);
        logCheck(slots[i]);
    }
    std::fflush(stdout);

    const std::filesystem::path stamp = port::longPath(data / "setup.done");
    const auto finish = [&](const char* text) {
        std::ofstream out(stamp, std::ios::binary | std::ios::trunc);
        out << "The game is set up (docs/SETUP.md \"RecompLauncher\").\n";
        out.close();
        if (!out) return fail("Could not write " + port::displayPath(stamp));
        say(1.0f, text);
        return 0;
    };
    // (Mods are prepared at the game's start, where F1 > Mods reports the ones that fail.)
    const Plan plan = makePlan(slots, *opts.game);
    if (plan.empty()) return finish("Already built");
    std::error_code ec;
    std::filesystem::remove(stamp, ec);

    Job job;
    startJob(job, slots, plan, *opts.game);
    std::string shown;
    for (bool done = false; !done;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        std::string stage;
        float f = 0.0f;
        {
            std::lock_guard lk(job.m);
            done = job.done;
            stage = job.stage;
            f = job.fraction;
            error = job.error;
        }
        if (done || stage == shown) continue;
        shown = stage;
        say(0.05f + 0.94f * f, stage);
    }
    if (!job.ok) return fail(error);
    return finish("Ready to play");
}

}  // namespace setup
