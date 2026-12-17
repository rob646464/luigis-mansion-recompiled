#include "port/mods.h"

#include "port/dol.h"
#include "port/vcdiff.h"
#include "port/zip.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

namespace port::mods {
namespace {

namespace fs = std::filesystem;

constexpr size_t kMaxMods = 500, kMaxFiles = zip::kMaxEntries;
constexpr std::uint64_t kMaxIni = 64u << 10;

// Patches known by their SHA-1: a bare .xdelta of one of these needs no mod.ini.
struct Known {
    const char *sha1, *name, *author, *version, *link, *description;
    unsigned games;
    bool accents;
};
constexpr Known kKnown[] = {
    {"8b3c47e2726d5aa8d9d6e9a95444216465074b42", "Português (Brasil)", "JumpmanClub Brasil", "1.0",
     "https://www.jumpmanclubbrasil.com.br/post/luigi-mansion-gamecube", "Fan translation of the USA game.",
     versionBit(GameVersion::USA), true},
};

// First folders that belong to the disc (or to a mod's layout): not a folder around the whole mod.
constexpr const char* kTopFolders[] = {"files",  "sys",  "load",     "glme01", "glmp01", "glmj01",   "ajioka",
                                       "cvs",    "audiores", "effect", "ending", "event",  "game",   "iwamoto",
                                       "kawano", "map",  "movie",    "nakamura", "model", "system"};

std::vector<Mod> sMods;

std::string u8(const fs::path& p) {
    const auto s = p.u8string();
    return std::string(s.begin(), s.end());
}
fs::path fromU8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

std::string sha1Hex(const void* p, size_t n) {
    std::string s;
    char two[3];
    for (const std::uint8_t v : dol::sha1(static_cast<const std::uint8_t*>(p), n)) {
        std::snprintf(two, sizeof(two), "%02x", v);
        s += two;
    }
    return s;
}

// One line of printable UTF-8: anything else becomes '?', at most about `max` bytes.
std::string clean(const std::string& in, size_t max) {
    std::string out;
    for (size_t i = 0; i < in.size() && out.size() < max;) {
        const auto at = [&](size_t k) { return static_cast<unsigned char>(in[i + k]); };
        const unsigned char c = at(0);
        const size_t n = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
        bool ok = n && i + n <= in.size() && c >= 0x20 && c != 0x7F;
        for (size_t k = 1; ok && k < n; k++) ok = (at(k) & 0xC0) == 0x80;
        if (ok && c == 0xC2 && at(1) < 0xA0) ok = false;  // C1 control characters
        if (ok) out.append(in, i, n);
        else out += c == '\t' ? ' ' : '?';
        i += ok ? n : 1;
    }
    const size_t a = out.find_first_not_of(' '), b = out.find_last_not_of(' ');
    return a == out.npos ? std::string() : out.substr(a, b - a + 1);
}

bool endsWith(const std::string& s, const std::string& end) {
    return s.size() >= end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0;
}
bool isPatchName(const std::string& lowerName) {
    return endsWith(lowerName, ".xdelta") || endsWith(lowerName, ".xdelta3") || endsWith(lowerName, ".vcdiff");
}
std::string baseName(const std::string& path) { return path.substr(path.rfind('/') + 1); }

std::vector<std::uint8_t> readFile(const fs::path& p, std::uint64_t max) {
    const std::string name = "\"" + clean(u8(p.filename()), 200) + "\"";
    std::error_code ec;
    const fs::path lp = longPath(p);
    const auto size = fs::file_size(lp, ec);
    if (ec) throw std::runtime_error(name + " could not be read");
    if (size > max) throw std::runtime_error(name + " is too large");
    std::vector<std::uint8_t> b(static_cast<size_t>(size));
    std::ifstream in(lp, std::ios::binary);
    in.read(reinterpret_cast<char*>(b.data()), std::streamsize(b.size()));
    if (size_t(in.gcount()) != b.size()) throw std::runtime_error(name + " could not be read");
    return b;
}

long long modTime(const fs::path& p) {
    std::error_code ec;
    const auto t = fs::last_write_time(longPath(p), ec);
    return ec ? 0 : static_cast<long long>(t.time_since_epoch().count());
}

// Everything in a mod: path inside it -> size. Links are not followed.
using Listing = std::map<std::string, std::uint64_t>;

void listFolder(const fs::path& at, const std::string& prefix, int depth, Listing& out, std::string& stamp) {
    if (depth > 16) throw std::runtime_error("its folders are nested too deeply");
    std::error_code ec;
    for (auto it = fs::directory_iterator(longPath(at), ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        std::error_code e;
        const auto type = it->symlink_status(e).type();  // (links and junctions are neither of the two)
        const fs::path file = at / it->path().filename();
        std::string path = prefix + u8(it->path().filename());
        if (type == fs::file_type::directory) {
            listFolder(file, path + "/", depth + 1, out, stamp);
        } else if (type == fs::file_type::regular && zip::safePath(path)) {
            if (out.size() >= kMaxFiles) throw std::runtime_error("it holds too many files");
            const auto size = it->file_size(e);
            out[path] = e ? 0 : size;
            stamp += path + " " + std::to_string(out[path]) + " " + std::to_string(modTime(file)) + "\n";
        }
    }
    if (ec) throw std::runtime_error("its folder could not be read");
}

unsigned parseGames(const std::string& text) {
    unsigned games = 0;
    std::string word;
    for (const char c : lower(text) + ",") {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            word += c;
            continue;
        }
        if (word == "glme01" || word == "usa" || word == "us") games |= versionBit(GameVersion::USA);
        else if (word == "glmp01" || word == "eur" || word == "europe" || word == "pal") games |= versionBit(GameVersion::PAL);
        else if (word == "glmj01" || word == "jpn" || word == "japan" || word == "jp") games |= versionBit(GameVersion::JPN);
        else if (word == "glm" || word == "all") games |= kAnyVersion;
        word.clear();
    }
    return games;
}

// mod.ini: "key = value" lines; sections, comments and unknown keys are ignored.
void readIni(Mod& m, const std::vector<std::uint8_t>& bytes) {
    std::string text(bytes.begin(), bytes.end());
    if (text.rfind("\xEF\xBB\xBF", 0) == 0) text.erase(0, 3);
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        while (!line.empty() && line.back() == '\r') line.pop_back();
        const auto eq = line.find('=');
        if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[' || eq == std::string::npos) continue;
        const std::string key = lower(clean(line.substr(0, eq), 40)), value = line.substr(eq + 1);
        if (key == "name") {
            if (const std::string name = clean(value, 120); !name.empty()) m.name = name;
        } else if (key == "author") {
            m.author = clean(value, 120);
        } else if (key == "version") {
            m.version = clean(value, 40);
        } else if (key == "description") {
            m.description = clean(value, 1000);
        } else if (key == "games" || key == "game") {
            m.games = parseGames(value);
            if (!m.games) m.problem = "It is for another game (" + clean(value, 60) + ").";
        } else if (key == "link") {
            const std::string link = clean(value, 300), l = lower(link);
            const bool web = l.rfind("https://", 0) == 0 || l.rfind("http://", 0) == 0;
            if (web && link.find_first_of(" \"<>\\^`{|}") == link.npos) m.link = link;
        }
    }
}

// Sorts a mod's contents into replacement files, patch, mod.ini and the rest.
void classify(Mod& m, const Listing& listing) {
    std::vector<std::pair<std::string, std::string>> paths;  // (path from the mod's root, path in the mod)
    for (const auto& [path, size] : listing) {
        const std::string name = lower(baseName(path));
        if (lower(path).rfind("__macosx/", 0) == 0 || name == ".ds_store" || name == "thumbs.db" || name == "desktop.ini") continue;
        paths.emplace_back(path, path);
    }
    // A folder around everything (zips often have one) is not part of the layout.
    for (int i = 0; i < 8 && !paths.empty(); i++) {
        const std::string top = paths[0].first.substr(0, paths[0].first.find('/')), l = lower(top);
        const bool around = std::all_of(paths.begin(), paths.end(), [&](const auto& p) {
            return p.first.size() > top.size() && p.first.compare(0, top.size(), top) == 0 && p.first[top.size()] == '/';
        });
        if (!around || std::any_of(std::begin(kTopFolders), std::end(kTopFolders), [&](const char* t) { return l == t; })) break;
        for (auto& p : paths) p.first.erase(0, top.size() + 1);
    }
    const auto strip = [](std::string& path, std::string& low, const std::string& folder) {
        if (low.rfind(folder + "/", 0) != 0) return false;
        path.erase(0, folder.size() + 1);
        low.erase(0, folder.size() + 1);
        return true;
    };
    std::set<std::pair<unsigned, std::string>> seen;
    for (auto& [path, source] : paths) {
        std::string low = lower(path);
        const std::string name = baseName(low);
        if (low == "mod.ini") {
            if (listing.at(source) > kMaxIni) throw std::runtime_error("its mod.ini is too large");
            readIni(m, read(m, source));
            continue;
        }
        if (isPatchName(name)) {
            if (!m.patch.empty()) m.problem = "It holds more than one .xdelta patch: keep one, or make a mod of each.";
            m.patch = source;
            continue;
        }
        if (name.rfind("tex1_", 0) == 0 || low.rfind("load/textures/", 0) == 0) {
            m.texturePack = true;
            continue;
        }
        unsigned games = kAnyVersion;
        for (int v = 0; v < kGameVersions && games == kAnyVersion; v++)
            if (strip(path, low, lower(gameId(GameVersion(v))))) games = versionBit(GameVersion(v));
        strip(path, low, "files");
        if (low == "sys/main.dol") path = low = "main.dol";
        if (low.rfind("sys/", 0) == 0) continue;  // (disc header, file table: not used)
        if (low.find('/') == low.npos && low != "main.dol" && low != "opening.bnr") continue;  // a readme, a picture, ...
        if (!seen.emplace(games, low).second) m.problem = "It holds the same file twice: " + clean(path, 200) + ".";
        m.files.push_back({path, games, listing.at(source), source});
    }
    if (m.problem.empty() && m.files.empty() && m.patch.empty())
        m.problem = m.texturePack ? "It is a texture pack: put its folder into the texture pack folder (Visuals > Texture packs)."
                                  : "It holds no disc files and no .xdelta patch (see docs/MODS.md for the layout).";
    // Without a mod.ini: files that are only for some versions say which ones the mod is for.
    if (m.games == kAnyVersion && m.patch.empty() && !m.files.empty()) {
        m.games = 0;
        for (const File& f : m.files) m.games |= f.games;
    }
}

// The patch itself: whether this port can read it, and its hash (known ones have a name).
struct PatchCheck {
    std::string sha1, problem;
};
PatchCheck checkPatch(const Mod& m) {
    PatchCheck c;
    try {
        auto bytes = read(m, m.patch);
        c.sha1 = sha1Hex(bytes.data(), bytes.size());
        const vcdiff::Patch check(std::move(bytes));  // every window header
        if (check.targetSize() < 0x2440) c.problem = "Its .xdelta is not a patch for a disc image.";
    } catch (const std::bad_alloc&) {
        c.problem = "There is not enough memory to read its .xdelta.";
    } catch (const std::exception& e) {
        c.problem = std::string("Its .xdelta cannot be used: ") + e.what() + ".";
    }
    return c;
}

void applyKnown(Mod& m) {
    for (const Known& k : kKnown) {
        if (m.patchSha1 != k.sha1) continue;
        m.name = k.name;
        m.author = k.author;
        m.version = k.version;
        m.description = k.description;
        m.link = k.link;
        m.games = k.games;
        m.accentsOffered = k.accents;
    }
}

Mod openMod(const fs::path& where) {
    Mod m;
    m.where = where;
    m.id = u8(where.filename());
    std::error_code ec;
    m.kind = fs::is_directory(longPath(where), ec) ? Mod::Kind::Folder
             : endsWith(lower(m.id), ".zip")        ? Mod::Kind::Zip
                                                    : Mod::Kind::Patch;
    m.name = clean(m.kind == Mod::Kind::Folder ? m.id : m.id.substr(0, m.id.rfind('.')), 120);
    std::string stamp;
    try {
        Listing listing;
        if (m.kind == Mod::Kind::Folder) {
            listFolder(where, "", 0, listing, stamp);
        } else {
            stamp = std::to_string(fs::file_size(longPath(where), ec)) + " " + std::to_string(modTime(where));
            if (m.kind == Mod::Kind::Patch) {
                listing[m.id] = 0;
            } else {
                const zip::Archive z(longPath(where));
                for (const auto& e : z.entries())
                    if (!listing.emplace(e.name, e.size).second) throw std::runtime_error("it holds the same file twice");
            }
        }
        classify(m, listing);
    } catch (const std::bad_alloc&) {
        m.problem = "There is not enough memory to read it.";
    } catch (const std::exception& e) {
        m.problem = std::string("It cannot be used: ") + e.what() + ".";
    }
    stamp = m.id + "\n" + stamp;
    m.fingerprint = sha1Hex(stamp.data(), stamp.size());
    return m;
}

// ---- mods.ini -------------------------------------------------------------------------------
struct Saved {
    std::string id;
    bool on = false, accents = true;
    std::string checked, sha1, problem;  // the patch check, for the mod with this fingerprint
    std::string errorFor, error;         // the last build's error, for that fingerprint
    std::string madeForOf;
    unsigned madeFor = 0;                // the version an unnamed patch turned out to be for
};
std::vector<Saved> sSaved;  // in list() order, then mods that are not in the folder at the moment

fs::path statePath() { return longPath(configDir() / "mods.ini"); }

std::vector<Saved> loadState() {
    std::vector<Saved> v;
    std::ifstream in(statePath());
    for (std::string line; std::getline(in, line) && v.size() < 4 * kMaxMods;) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line == "[mod]") {
            v.emplace_back();
            continue;
        }
        const auto eq = line.find('=');
        if (v.empty() || eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        const auto sp = value.find(' ');
        const std::string first = value.substr(0, sp), rest = sp == std::string::npos ? std::string() : value.substr(sp + 1);
        Saved& s = v.back();
        if (key == "id") s.id = value;
        else if (key == "on") s.on = value == "1";
        else if (key == "accents") s.accents = value != "0";
        else if (key == "patch") s.checked = first, s.sha1 = rest;
        else if (key == "patch_problem") s.problem = clean(value, 500);
        else if (key == "error") s.errorFor = first, s.error = clean(rest, 900);
        else if (key == "made_for") s.madeForOf = first, s.madeFor = parseGames(rest);
    }
    return v;
}

void writeState(const std::vector<Saved>& v) {
    std::error_code ec;
    if (v.empty() && !fs::exists(statePath(), ec)) return;
    fs::path tmp = statePath();
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary);
        out << "; Order (first wins) and switches of the mods: F1 > Mods, docs/MODS.md\n";
        for (const Saved& s : v) {
            out << "\n[mod]\nid=" << s.id << "\non=" << int(s.on) << '\n';
            if (!s.accents) out << "accents=0\n";
            if (!s.checked.empty()) out << "patch=" << s.checked << ' ' << s.sha1 << '\n';
            if (!s.problem.empty()) out << "patch_problem=" << s.problem << '\n';
            if (!s.error.empty()) out << "error=" << s.errorFor << ' ' << s.error << '\n';
            if (s.madeFor) {
                out << "made_for=" << s.madeForOf;
                for (int i = 0; i < kGameVersions; i++)
                    if (s.madeFor & versionBit(GameVersion(i))) out << ' ' << gameId(GameVersion(i));
                out << '\n';
            }
        }
        out.close();
        if (!out) ec = std::make_error_code(std::errc::io_error);
    }
    if (!ec) fs::rename(tmp, statePath(), ec);
    if (ec) std::printf("[mods] mods.ini could not be written: %s\n", ec.message().c_str());
}

}  // namespace

std::string lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = char(c + 32);
    return s;
}

std::string gamesText(unsigned games) {
    static constexpr const char* kNames[kGameVersions] = {"USA", "European", "Japanese"};
    std::string s;
    for (int i = 0; i < kGameVersions; i++)
        if (games & versionBit(GameVersion(i))) s += (s.empty() ? "" : ", ") + std::string(kNames[i]);
    return s;
}

fs::path dir() { return dataDir() / "mods"; }
fs::path cacheDir() { return dataDir() / "mods_cache"; }

std::vector<Mod>& list() { return sMods; }

std::vector<std::uint8_t> read(const Mod& mod, const std::string& source) {
    if (mod.kind == Mod::Kind::Patch) return readFile(mod.where, zip::kMaxFile);
    if (mod.kind == Mod::Kind::Zip) {
        zip::Archive z(longPath(mod.where));
        for (const auto& e : z.entries())
            if (e.name == source) return z.read(e);
        throw std::runtime_error("\"" + clean(source, 200) + "\" could not be read");
    }
    std::string path = source;
    if (!zip::safePath(path)) throw std::runtime_error("unsafe file name");
    fs::path p = mod.where;
    for (const auto& part : fromU8(path)) {  // (not through a link that appeared since the scan)
        p /= part;
        std::error_code ec;
        const auto type = fs::symlink_status(longPath(p), ec).type();
        if (type != fs::file_type::directory && type != fs::file_type::regular)
            throw std::runtime_error("\"" + clean(path, 200) + "\" could not be read");
    }
    return readFile(p, zip::kMaxFile);
}

void scan() {
    sMods.clear();
    std::error_code ec;
    if (!fs::is_directory(longPath(dir()), ec)) return;
    sSaved = loadState();
    std::vector<Mod> found;
    for (auto it = fs::directory_iterator(longPath(dir()), ec); !ec && it != fs::directory_iterator() && found.size() < kMaxMods;
         it.increment(ec)) {
        std::error_code e;
        const auto type = it->symlink_status(e).type();
        const std::string id = u8(it->path().filename()), low = lower(id);
        if (id.empty() || id[0] == '.' || id.find_first_of("\r\n") != id.npos) continue;
        if (type == fs::file_type::directory ||
            (type == fs::file_type::regular && (endsWith(low, ".zip") || isPatchName(low))))
            found.push_back(openMod(dir() / it->path().filename()));
    }
    std::sort(found.begin(), found.end(), [](const Mod& a, const Mod& b) { return lower(a.id) < lower(b.id); });
    // The player's order first, then the mods that are new in the folder (off).
    std::vector<Saved> next;
    bool checked = false;
    const auto take = [&](Mod& m, Saved s) {
        if (!m.patch.empty() && m.problem.empty()) {
            if (s.checked != m.fingerprint) {
                const PatchCheck c = checkPatch(m);
                s.checked = m.fingerprint;
                s.sha1 = c.sha1;
                s.problem = c.problem;
                checked = true;
            }
            m.patchSha1 = s.sha1;
            m.problem = s.problem;
            applyKnown(m);
            if (m.games == kAnyVersion && s.madeFor && s.madeForOf == m.fingerprint) m.games = s.madeFor;
        }
        m.on = s.on;
        m.accents = s.accents;
        if (s.errorFor == m.fingerprint) m.error = s.error;
        next.push_back(std::move(s));
        sMods.push_back(std::move(m));
        m.id.clear();  // taken
    };
    for (const Saved& s : sSaved)
        for (Mod& m : found)
            if (!m.id.empty() && m.id == s.id) take(m, s);
    for (Mod& m : found) {
        if (m.id.empty()) continue;
        Saved s;
        s.id = m.id;
        take(m, s);
    }
    const auto taken = [&](const Saved& s) {
        return std::any_of(next.begin(), next.end(), [&](const Saved& n) { return n.id == s.id; });
    };
    for (const Saved& s : sSaved)  // a mod taken out of the folder keeps its settings
        if (!taken(s)) next.push_back(s);
    sSaved = std::move(next);
    if (checked) writeState(sSaved);
    for (const Mod& m : sMods)
        std::printf("[mods] %s %s (%s)%s%s\n", m.on ? "on: " : "off:", m.id.c_str(), gamesText(m.games).c_str(),
                    m.problem.empty() && m.error.empty() ? "" : ": ", (m.problem.empty() ? m.error : m.problem).c_str());
}

void save() {
    std::vector<Saved> next;
    for (const Mod& m : sMods) {
        Saved s;
        for (const Saved& o : sSaved)
            if (o.id == m.id) s = o;
        s.id = m.id;
        s.on = m.on;
        s.accents = m.accents;
        s.error = clean(m.error, 900);
        s.errorFor = m.fingerprint;
        if (!m.patch.empty() && m.games != kAnyVersion) {
            s.madeFor = m.games;
            s.madeForOf = m.fingerprint;
        }
        next.push_back(std::move(s));
    }
    const size_t listed = next.size();
    for (const Saved& o : sSaved)
        if (std::none_of(next.begin(), next.begin() + std::ptrdiff_t(listed), [&](const Saved& n) { return n.id == o.id; }))
            next.push_back(o);
    sSaved = std::move(next);
    writeState(sSaved);
}

std::string add(const std::string& utf8Path) {
    const fs::path from = fromU8(utf8Path);
    const std::string name = clean(u8(from.filename()), 200), low = lower(name);
    std::error_code ec;
    if (fs::is_directory(longPath(from), ec)) return "A mod that is a folder: copy it into the mods folder (\"Open mods folder\").";
    if (endsWith(low, ".rar") || endsWith(low, ".7z"))
        return "\"" + name + "\" must be unpacked first: then choose the .xdelta inside, or put the unpacked folder into the mods folder.";
    if (!endsWith(low, ".zip") && !isPatchName(low)) return "\"" + name + "\" is neither a .zip nor an .xdelta file.";
    Mod m = openMod(from);
    if (m.problem.empty() && !m.patch.empty()) m.problem = checkPatch(m).problem;
    if (!m.problem.empty()) return "\"" + name + "\" was not added. " + m.problem;
    const fs::path to = dir() / from.filename();
    if (!fs::equivalent(longPath(from), longPath(to), ec)) {  // (else it is already there)
        fs::create_directories(longPath(dir()), ec);
        fs::path tmp = to;
        tmp += ".tmp";
        fs::copy_file(longPath(from), longPath(tmp), fs::copy_options::overwrite_existing, ec);
        if (!ec) fs::rename(longPath(tmp), longPath(to), ec);
        if (ec) {
            std::error_code e2;
            fs::remove(longPath(tmp), e2);
            return "\"" + name + "\" could not be copied to the mods folder: " + ec.message() + ".";
        }
    }
    const bool known = std::any_of(sMods.begin(), sMods.end(), [&](const Mod& o) { return o.id == m.id; });
    scan();
    for (size_t i = 0; i < sMods.size(); i++) {
        if (sMods[i].id != m.id) continue;
        sMods[i].on = true;
        sMods[i].error.clear();
        if (!known) std::rotate(sMods.begin(), sMods.begin() + std::ptrdiff_t(i), sMods.begin() + std::ptrdiff_t(i) + 1);
        break;
    }
    save();
    std::printf("[mods] added %s\n", name.c_str());
    return {};
}

bool anyOn() {
    std::error_code ec;
    if (!fs::is_directory(longPath(dir()), ec)) return false;
    const auto v = loadState();
    return std::any_of(v.begin(), v.end(), [](const Saved& s) { return s.on; });
}

void allOff() {
    auto v = loadState();
    for (Saved& s : v) s.on = false;
    writeState(v);
}

fs::path touchedFile(const Mod& mod, GameVersion v) {
    return cacheDir() / "changes" / (mod.fingerprint + (mod.accentsOffered && mod.accents ? "a-" : "-") + gameId(v) + ".txt");
}

std::vector<std::string> touched(const Mod& mod, GameVersion v) {
    std::vector<std::string> out;
    if (std::ifstream in(longPath(touchedFile(mod, v))); in) {
        for (std::string line; std::getline(in, line);) out.push_back(line);
        return out;
    }
    for (const File& f : mod.files)
        if (f.games & versionBit(v) && f.path != "main.dol") out.push_back(lower(f.path));
    return out;
}

std::vector<Conflict> conflicts(const std::vector<Mod>& mods, GameVersion v) {
    struct Range {
        unsigned long first, last;
        size_t mod;
    };
    std::map<std::string, std::vector<size_t>> files;  // path -> mods, highest priority first
    std::vector<Range> ranges;
    for (size_t i = 0; i < mods.size(); i++) {
        if (!mods[i].active(v)) continue;
        for (const std::string& t : touched(mods[i], v)) {
            if (t == "code") continue;
            if (t.rfind("dol ", 0) == 0) {
                char* end = nullptr;
                const unsigned long a = std::strtoul(t.c_str() + 4, &end, 16);
                ranges.push_back({a, *end == '-' ? std::strtoul(end + 1, nullptr, 16) : a, i});
            } else if (files[t].empty() || files[t].back() != i) {
                files[t].push_back(i);
            }
        }
    }
    std::vector<Conflict> out;
    const auto report = [&](const std::string& what, const std::vector<size_t>& who) {
        Conflict c{what, mods[who[0]].name, {}};
        for (size_t i = 1; i < who.size(); i++) c.losers.push_back(mods[who[i]].name);
        out.push_back(std::move(c));
    };
    for (const auto& [path, who] : files) {
        std::vector<size_t> all = who;
        // A whole archive also replaces what mods below it changed inside.
        const auto add = [&](const std::vector<size_t>& others) {
            for (const size_t m : others)
                if (m > who[0] && std::find(all.begin(), all.end(), m) == all.end()) all.push_back(m);
        };
        const std::string inside = path + "/";
        for (auto it = files.lower_bound(inside); it != files.end() && it->first.compare(0, inside.size(), inside) == 0; ++it)
            add(it->second);
        // A file inside an archive also wins over the whole archive of a mod below it.
        for (size_t slash = path.find('/'); slash != path.npos; slash = path.find('/', slash + 1))
            if (const auto it = files.find(path.substr(0, slash)); it != files.end()) add(it->second);
        std::sort(all.begin(), all.end());
        if (all.size() > 1) report(path, all);
    }
    // Overlapping changes of the main.dol, once per pair of mods.
    std::sort(ranges.begin(), ranges.end(), [](const Range& a, const Range& b) { return a.first < b.first; });
    std::set<std::pair<size_t, size_t>> pairs;
    for (size_t i = 0; i < ranges.size(); i++)
        for (size_t k = i + 1; k < ranges.size() && ranges[k].first <= ranges[i].last; k++)
            if (ranges[i].mod != ranges[k].mod)
                pairs.emplace(std::min(ranges[i].mod, ranges[k].mod), std::max(ranges[i].mod, ranges[k].mod));
    for (const auto& [a, b] : pairs) report("the game program (menu texts and tables in the main.dol)", {a, b});
    return out;
}

}  // namespace port::mods
