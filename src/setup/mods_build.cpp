// Applies the player's mods to the files of their own disc image (docs/MODS.md). Each mod is
// first compared with the retail disc on its own, then the results are laid over each other from
// the lowest priority to the highest, so a file only one mod changes always comes from that mod.
//
// Whole-disc .xdelta patches: the patched image is never written. The patch is decoded window by
// window in memory, its file table is read, and every file is compared with the disc's.
//
// What a mod holds or decodes to is untrusted: sizes and offsets are checked, and its disc paths
// are only compared with the disc's and written to the manifest, never used as host file names.
#include "setup/mods_build.h"

#include "port/dol.h"
#include "port/vcdiff.h"
#include "recomp/rarc.h"
#include "recomp/version.h"
#include "recompiler/recompiler.h"
#include "setup/arc.h"
#include "setup/embedded.h"
#include "setup/translation_accents.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <stdexcept>
#include <utility>

namespace setup {
namespace {

using port::mods::Mod;
using Bytes = std::vector<std::uint8_t>;
using Progress = std::function<void(float)>;

constexpr size_t kMaxFst = 4u << 20, kMaxDol = 16u << 20;
constexpr size_t kMaxFile = 64u << 20, kMaxTotal = 256u << 20;  // changed files kept

struct Cancelled {};

std::uint32_t be32(const std::uint8_t* p) {
    return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 | p[3];
}

struct Entry {
    std::string path;
    std::uint32_t offset, size;
};

// The files of a GameCube file table.
std::vector<Entry> parseFst(const Bytes& fst) {
    const auto bad = [] { return std::runtime_error("the disc's file table is not valid"); };
    if (fst.size() < 12) throw bad();
    const std::uint32_t count = be32(&fst[8]);
    if (!count || count > fst.size() / 12) throw bad();
    const size_t names = size_t(count) * 12;
    std::vector<Entry> files;
    std::vector<std::pair<std::uint32_t, size_t>> dirs;  // (end index, length of the path above it)
    std::string path = "/";
    for (std::uint32_t i = 1; i < count; i++) {
        while (!dirs.empty() && i >= dirs.back().first) {
            path.resize(dirs.back().second);
            dirs.pop_back();
        }
        const std::uint8_t* e = &fst[size_t(i) * 12];
        std::string name;
        for (size_t p = names + (be32(e) & 0xFFFFFF);; p++) {
            if (p >= fst.size() || name.size() > 255) throw bad();
            if (!fst[p]) break;
            if (fst[p] < 0x20) throw bad();  // (the manifest is a text file)
            name += char(fst[p]);
        }
        if (e[0]) {
            const std::uint32_t end = be32(e + 8);
            if (end <= i || end > count || dirs.size() > 32) throw bad();
            dirs.emplace_back(end, path.size());
            path += name + "/";
        } else {
            files.push_back({path + name, be32(e + 4), be32(e + 8)});
        }
    }
    return files;
}

std::string sha1Hex(const Bytes& b) {
    const auto d = port::dol::sha1(b.data(), b.size());
    return hex(d.data(), d.size());
}

// ---- The main.dol -----------------------------------------------------------------------------
struct DolSection {
    std::uint32_t off, addr, size;
    bool code;
};
std::vector<DolSection> dolSections(const Bytes& dol) {
    if (dol.size() < 0x100 || dol.size() > kMaxDol) throw std::runtime_error("the main.dol is not valid");
    std::vector<DolSection> v;
    for (size_t s = 0; s < 18; s++) {
        const DolSection d{be32(&dol[s * 4]), be32(&dol[0x48 + s * 4]), be32(&dol[0x90 + s * 4]), s < 7};
        if (!d.size) continue;
        if (d.off > dol.size() || d.size > dol.size() - d.off) throw std::runtime_error("the main.dol is not valid");
        v.push_back(d);
    }
    return v;
}

// Calls fn(section, first, end) for every changed range; ranges are joined over gaps of up to
// 8 equal bytes.
template <class Fn>
void dolRanges(const Bytes& a, const Bytes& b, const Fn& fn) {
    for (const DolSection& s : dolSections(a)) {
        for (std::uint32_t i = 0; i < s.size;) {
            if (a[s.off + i] == b[s.off + i]) {
                i++;
                continue;
            }
            std::uint32_t end = i + 1;
            for (std::uint32_t j = end; j < s.size && j < end + 8; j++)
                if (a[s.off + j] != b[s.off + j]) end = j + 1;
            fn(s, i, end);
            i = end;
        }
    }
}

// Whether a mod's main.dol differs from the disc's only inside its sections; `code`: also in the code.
void checkDol(const Bytes& retail, const Bytes& dol, bool& code) {
    code = false;
    if (dol.size() != retail.size() || std::memcmp(retail.data(), dol.data(), 0x100) != 0)
        throw std::runtime_error("it changes the layout of the game program (main.dol), which is not supported");
    size_t total = 0, inside = 0;
    for (size_t i = 0; i < retail.size(); i++) total += retail[i] != dol[i];
    for (const DolSection& s : dolSections(retail))
        for (std::uint32_t i = 0; i < s.size; i++)
            if (retail[s.off + i] != dol[s.off + i]) {
                inside++;
                code |= s.code;
            }
    if (inside != total)
        throw std::runtime_error("it changes the game program (main.dol) outside its sections, which is not supported");
}

lmrc::Input recompilerInput(const Disc& disc) {
    const port::GameVersion v = disc.version();
    lmrc::Input in;
    in.dol = disc.dol();
    in.version = port::gameId(v);
    in.symbols = std::string(embedded::symbols(v));
    in.splits = std::string(embedded::splits(v));
    in.versionMap = std::string(embedded::versionMap(v));
    in.hooks = std::string(embedded::hooks());
    return in;
}

// ---- One mod ----------------------------------------------------------------------------------
struct Layer {
    std::map<std::string, Bytes> whole;                         // disc path -> new contents
    std::map<std::string, std::map<std::string, Bytes>> inner;  // archive -> file inside it -> contents
    Bytes dol;                                                  // empty: unchanged
    std::vector<lmrc::ChangedFunction> functions;               // of the dol
    size_t total = 0;                                           // bytes kept
    void add(size_t n) {
        total += n;
        if (n > kMaxFile || total > kMaxTotal) throw std::runtime_error("it changes too much of the disc");
    }
};

struct Base {
    Disc& disc;
    std::map<std::string, std::string> paths;  // lower case -> the disc's own spelling
    char id[6];
};

void fromPatch(const Base& base, const Mod& mod, Layer& out, const std::atomic<bool>& cancel, const Progress& progress) {
    const Disc& disc = base.disc;
    const bool accented = mod.accents && accents::known(mod.patchSha1);
    port::vcdiff::Patch patch(port::mods::read(mod, mod.patch));
    patch.setSource(disc.imageSize(),
                    [&](std::uint64_t off, std::uint8_t* dst, size_t len) { return disc.readImage(off, dst, len); });
    std::uint8_t header[0x440];
    patch.read(0, header, sizeof(header));
    if (be32(header + 0x1C) != 0xC2339F3D || std::memcmp(header, base.id, sizeof(base.id)) != 0)
        throw std::runtime_error(std::string("its patch does not produce a disc of this version (") +
                                 std::string(base.id, sizeof(base.id)) + ")");
    const std::uint32_t dolAt = be32(header + 0x420), fstAt = be32(header + 0x424), fstSize = be32(header + 0x428);
    if (fstSize > kMaxFst) throw std::runtime_error("the patched disc's file table is not valid");
    Bytes fst(fstSize);
    patch.read(fstAt, fst.data(), fst.size());
    auto files = parseFst(fst);
    Bytes dol(disc.dol().size());  // (checkDol wants the same section table, so the patched one is as long)
    patch.read(dolAt, dol.data(), dol.size());
    const bool letters = accented && accents::applyToDol(dol);  // (without the letters the messages stay)
    if (dol != disc.dol()) out.dol = std::move(dol);

    std::stable_sort(files.begin(), files.end(), [](const Entry& a, const Entry& b) { return a.offset < b.offset; });
    std::uint64_t all = 0, done = 0;
    for (const Entry& f : files) all += f.size;
    Bytes mine, theirs;
    int corrected = 0;
    for (const Entry& f : files) {
        if (cancel) throw Cancelled{};
        progress(all ? float(double(done) / double(all)) : 1.0f);
        done += f.size;
        if (f.size > patch.targetSize()) throw std::runtime_error("the patched disc's file table is not valid");
        theirs.resize(f.size);
        patch.read(f.offset, theirs.data(), theirs.size());
        if (disc.readFile(f.path.c_str(), mine) && mine == theirs) continue;
        if (letters) corrected += accents::applyToEvent(f.path, theirs);
        out.add(theirs.size());
        out.whole[f.path] = theirs;
    }
    if (letters) std::printf("[mods] %s: accented letters added to %d messages\n", mod.name.c_str(), corrected);
}

void fromFiles(const Base& base, const Mod& mod, Layer& out, const std::atomic<bool>& cancel, const Progress& progress) {
    const Disc& disc = base.disc;
    const port::GameVersion v = disc.version();
    std::map<std::string, const port::mods::File*> use;  // by lower-case path; a version's own folder wins
    for (const auto& f : mod.files)
        if (f.games & port::mods::versionBit(v)) {
            auto& slot = use[port::mods::lower(f.path)];
            if (!slot || f.games != port::mods::kAnyVersion) slot = &f;
        }
    unsigned unknown = 0, known = 0;
    std::string firstUnknown;
    size_t n = 0;
    Bytes retail;
    for (const auto& [low, f] : use) {
        if (cancel) throw Cancelled{};
        progress(float(n++) / float(use.size()));
        if (low == "main.dol") {
            Bytes dol = port::mods::read(mod, f->source);
            // (Some tools pad the file.)
            if (dol.size() > disc.dol().size()) dol.resize(disc.dol().size());
            known++;
            if (dol != disc.dol()) out.dol = std::move(dol);
            continue;
        }
        // A file of the disc, or <archive on the disc>/<file inside it>.
        auto at = base.paths.find("/" + low);
        std::string inside;
        for (size_t slash = low.find('/'); at == base.paths.end() && slash != low.npos; slash = low.find('/', slash + 1)) {
            at = base.paths.find("/" + low.substr(0, slash));
            if (at != base.paths.end()) inside = low.substr(slash + 1);
        }
        if (at == base.paths.end()) {
            if (!unknown++) firstUnknown = f->path;
            continue;
        }
        Bytes data = port::mods::read(mod, f->source);
        if (!disc.readFile(at->second.c_str(), retail)) throw std::runtime_error("a file of the disc could not be read");
        if (inside.empty()) {
            known++;
            if (data == retail) continue;
            out.add(data.size());
            out.whole[at->second] = std::move(data);
            continue;
        }
        const Bytes raw = arc::decompress(retail);
        if (raw.size() < 4 || std::memcmp(raw.data(), "RARC", 4) != 0)
            throw std::runtime_error("\"" + f->path + "\" is in a folder named like a disc file that is not an archive");
        bool found = false;
        for (const auto& [name, e] : arc::rarcFiles(raw)) {
            if (port::mods::lower(name) != inside) continue;
            found = true;
            known++;
            if (arc::member(raw, e) == data) break;
            out.add(data.size());
            out.inner[at->second][name] = std::move(data);
            break;
        }
        if (!found && !unknown++) firstUnknown = f->path;
    }
    if (!known && !use.empty())
        throw std::runtime_error("none of its files is on this disc (for example \"" + firstUnknown + "\")");
    if (unknown)
        std::printf("[mods] %s: %u files are not on this disc and were ignored (the first: %s)\n", mod.name.c_str(), unknown,
                    firstUnknown.c_str());
}

// What the mod changes, for the conflict list (port::mods::touched).
void writeTouched(const Mod& mod, const Disc& disc, const Layer& l) {
    std::string text;
    if (!l.functions.empty()) text += "code\n";
    for (const auto& [path, data] : l.whole) text += port::mods::lower(path.substr(1)) + "\n";
    for (const auto& [path, files] : l.inner)
        for (const auto& [name, data] : files) text += port::mods::lower(path.substr(1) + "/" + name) + "\n";
    if (!l.dol.empty())
        dolRanges(disc.dol(), l.dol, [&](const DolSection& s, std::uint32_t first, std::uint32_t end) {
            char line[32];
            std::snprintf(line, sizeof(line), "dol %08x-%08x\n", s.addr + first, s.addr + end - 1);
            text += line;
        });
    const auto file = port::longPath(port::mods::touchedFile(mod, disc.version()));
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    std::ofstream(file, std::ios::binary) << text;
}

}  // namespace

bool buildMods(Disc& disc, const std::vector<Mod>& mods, const std::filesystem::path& outDir, const std::atomic<bool>& cancel,
               const Progress& progress, ModsResult& result, std::string& error) {
    using port::vcdiff::Error;
    const std::filesystem::path out = port::longPath(outDir);
    std::error_code ec;
    try {
        result = {};
        std::filesystem::remove_all(out, ec);
        Base base{disc, {}, {}};
        std::uint8_t header[0x440];
        if (!disc.readImage(0, header, sizeof(header))) throw std::runtime_error("the disc image could not be read");
        std::memcpy(base.id, header, sizeof(base.id));
        Bytes fst(std::min<size_t>(be32(header + 0x428), kMaxFst));
        if (!disc.readImage(be32(header + 0x424), fst.data(), fst.size())) throw std::runtime_error("the disc image could not be read");
        for (const Entry& f : parseFst(fst)) base.paths[port::mods::lower(f.path)] = f.path;

        std::map<std::string, Bytes> files;                      // what the game will get
        std::map<std::string, std::map<std::string, Bytes>> inner;  // changes inside archives not yet written
        Bytes dol = disc.dol();
        bool code = false;
        std::map<std::uint32_t, std::string> functions;  // changed function -> name of the mod
        // From the highest priority down for the code (one mod per function), so that check runs first.
        std::vector<std::pair<const Mod*, Layer>> layers;
        for (size_t i = 0; i < mods.size(); i++) {
            const Mod& mod = mods[i];
            const Progress step = [&](float f) { progress((float(i) + f) / float(mods.size())); };
            Layer l;
            std::string why;
            try {
                if (!mod.patch.empty()) {
                    if (const char* name = port::dol::translatedDol(disc.dol().data(), disc.dol().size()))
                        throw std::runtime_error(std::string("this disc image already contains ") + name +
                                                 ", and a disc image patch needs the unmodified disc");
                    fromPatch(base, mod, l, cancel, step);
                }
                if (!mod.files.empty()) {
                    Layer own;
                    fromFiles(base, mod, own, cancel, step);
                    for (auto& [path, data] : own.whole) {
                        l.add(data.size());
                        l.whole[path] = std::move(data);
                    }
                    l.inner = std::move(own.inner);
                    if (!own.dol.empty()) {
                        if (!l.dol.empty()) throw std::runtime_error("it has both an .xdelta patch and a main.dol that change the game program");
                        l.dol = std::move(own.dol);
                    }
                }
                if (!l.dol.empty()) {
                    bool changesCode = false;
                    checkDol(disc.dol(), l.dol, changesCode);
                    std::string problem;
                    if (!lmrc::checkCodeChanges(recompilerInput(disc), l.dol, recomp::ver::codeAddresses(disc.version()), l.functions,
                                                problem))
                        throw std::runtime_error("it changes the game's code in a way this port does not support: " + problem);
                    for (const auto& f : l.functions)
                        if (const auto it = functions.find(f.address); it != functions.end())
                            throw std::runtime_error("it changes the same part of the game's code as \"" + it->second + "\" (" + f.name + ")");
                    for (const auto& f : l.functions) functions[f.address] = mod.name;
                    if (changesCode) {
                        std::printf("[mods] %s changes %zu functions of the game:", mod.name.c_str(), l.functions.size());
                        for (const auto& f : l.functions) std::printf(" %s", f.name.c_str());
                        std::printf("\n");
                        result.codeMods.push_back(mod.id);
                        code = true;
                    }
                }
                writeTouched(mod, disc, l);
            } catch (const Error& e) {
                why = e.kind == Error::Kind::Source
                          ? std::string("Its patch does not fit this disc image (") + e.what() +
                                "). Either it was made for another version of the game, or the disc image is modified or damaged: "
                                "it needs a complete, unmodified image (ISO or RVZ)."
                          : std::string("Its patch cannot be used: ") + e.what() + ".";
            } catch (const std::bad_alloc&) {
                why = "There is not enough memory to prepare it.";
            } catch (const std::exception& e) {
                why = std::string("It could not be used: ") + e.what() + ".";
            }
            if (!why.empty()) {
                std::printf("[mods] %s: %s\n", mod.name.c_str(), why.c_str());
                result.failures.push_back({mod.id, why});
                continue;
            }
            size_t inside = 0;
            for (const auto& [path, members] : l.inner) inside += members.size();
            std::printf("[mods] %s: %zu files, %zu files inside archives%s\n", mod.name.c_str(), l.whole.size(), inside,
                        l.dol.empty() ? "" : ", main.dol");
            layers.emplace_back(&mod, std::move(l));
        }

        // Lowest priority first.
        for (auto it = layers.rbegin(); it != layers.rend(); ++it) {
            Layer& l = it->second;
            for (auto& [path, data] : l.whole) {
                inner.erase(path);  // (a whole archive replaces what was changed inside it)
                files[path] = std::move(data);
            }
            for (auto& [path, members] : l.inner)
                for (auto& [name, data] : members) inner[path][name] = std::move(data);
            if (!l.dol.empty())
                for (size_t i = 0; i < dol.size(); i++)
                    if (l.dol[i] != disc.dol()[i]) dol[i] = l.dol[i];
        }
        for (auto& [path, members] : inner) {
            if (cancel) throw Cancelled{};
            Bytes whole;
            if (const auto it = files.find(path); it != files.end()) whole = it->second;
            else if (!disc.readFile(path.c_str(), whole)) throw std::runtime_error("a file of the disc could not be read");
            const bool packed = whole.size() >= 4 && (!std::memcmp(whole.data(), "Yay0", 4) || !std::memcmp(whole.data(), "Yaz0", 4));
            try {
                Bytes raw = arc::rarcRepack(arc::decompress(whole), members);
                files[path] = packed ? recomp::rarc::yay0Compress(raw) : std::move(raw);
            } catch (const std::exception& e) {  // (the archive itself came from another mod)
                std::printf("[mods] %s could not be changed: %s\n", path.c_str(), e.what());
            }
        }

        std::filesystem::create_directories(out / "files");
        std::string manifest;
        size_t total = 0, data = 0;
        unsigned n = 0;
        bool text = false;
        const auto write = [&](const std::filesystem::path& p, const Bytes& b) {
            std::ofstream o(p, std::ios::binary);
            o.write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
            o.close();
            if (!o) throw std::runtime_error("the changed files could not be written to the data folder");
        };
        for (auto& [path, b] : files) {
            total += b.size();
            if (total > kMaxTotal) throw std::runtime_error("together they change too much of the disc");
            write(out / "files" / (std::to_string(n) + ".bin"), b);
            manifest += "file " + std::to_string(n++) + " " + std::to_string(b.size()) + " " + sha1Hex(b) + " " + path + "\n";
            const std::string low = port::mods::lower(path);
            text |= low.rfind("/event/", 0) == 0;
            result.changed.insert(low);
            disc.overrideFile(path, std::move(b));
        }
        dolRanges(disc.dol(), dol, [&](const DolSection& s, std::uint32_t first, std::uint32_t end) {
            char at[16];
            std::snprintf(at, sizeof(at), "%08x", s.addr + first);
            manifest += std::string("data ") + at + " " + hex(&dol[s.off + first], end - first) + "\n";
            text |= !s.code;
            data++;
        });
        if (text) manifest += "text\n";
        if (code) {
            manifest += "code\n";
            write(out / "main.dol", dol);
            result.dol = dol;
        }
        std::ofstream m(out / "manifest.txt", std::ios::binary);
        m << manifest;
        m.close();
        if (!m) throw std::runtime_error("the changed files could not be written to the data folder");
        std::printf("[mods] %zu mods: %u disc files changed (%.1f MB), %zu changes to the main.dol\n", layers.size(), n, double(total) / 1e6,
                    data);
        return true;
    } catch (const Cancelled&) {
        error = "Cancelled.";
    } catch (const std::bad_alloc&) {
        error = "The mods could not be prepared: not enough memory.";
    } catch (const std::exception& e) {
        error = std::string("The mods could not be prepared: ") + e.what() + ".";
    }
    std::filesystem::remove_all(out, ec);
    return false;
}

}  // namespace setup
