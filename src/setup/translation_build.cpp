// Fan translation overlay from the player's xdelta patch and their own USA disc image
// (docs/SETUP.md "Fan translations"). The patched disc image is never written: the patch is
// decoded window by window in memory, its file table is read, and every file is compared with
// the disc's. What the patch decodes to is untrusted: sizes and offsets are checked, and disc
// paths are only written to the manifest, never used as host file names.
#include "setup/translation_build.h"

#include "port/dol.h"
#include "port/vcdiff.h"
#include "recomp/translation.h"
#include "setup/translation_accents.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace setup {
namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr size_t kMaxFst = 4u << 20, kMaxDol = 16u << 20;
constexpr size_t kMaxFile = 64u << 20, kMaxTotal = 256u << 20;  // changed files kept

std::uint32_t be32(const std::uint8_t* p) {
    return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 | p[3];
}

struct Entry {
    std::string path;
    std::uint32_t offset, size;
};

// The files of a GameCube file table.
std::vector<Entry> parseFst(const Bytes& fst) {
    const auto bad = [] { return std::runtime_error("the patched disc's file table is not valid"); };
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

// The changed bytes of the main.dol as "data" manifest lines. Only data sections may differ: the
// game's code was recompiled from the original.
std::string dolChanges(const Bytes& a, const Bytes& b) {
    if (std::memcmp(a.data(), b.data(), 0x100) != 0)
        throw std::runtime_error("the patch changes the layout of the game program, which is not supported");
    std::string lines;
    size_t inSections = 0, total = 0, ranges = 0;
    for (size_t i = 0; i < a.size(); i++) total += a[i] != b[i];
    for (int s = 0; s < 18; s++) {
        const std::uint32_t off = be32(&a[size_t(s) * 4]), addr = be32(&a[0x48 + size_t(s) * 4]),
                            size = be32(&a[0x90 + size_t(s) * 4]);
        if (!size) continue;
        if (off > a.size() || size > a.size() - off) throw std::runtime_error("the main.dol is not valid");
        for (std::uint32_t i = 0; i < size;) {
            if (a[off + i] == b[off + i]) {
                i++;
                continue;
            }
            if (s < 7) throw std::runtime_error("the patch changes the game's program code, which is not supported");
            std::uint32_t end = i + 1;  // joined over gaps of up to 8 equal bytes
            for (std::uint32_t j = end; j < size && j < end + 8; j++)
                if (a[off + j] != b[off + j]) end = j + 1;
            for (std::uint32_t j = i; j < end; j++) inSections += a[off + j] != b[off + j];
            char at[16];
            std::snprintf(at, sizeof(at), "%08x", addr + i);
            lines += std::string("data ") + at + " " + hex(&b[off + i], end - i) + "\n";
            ranges++;
            i = end;
        }
    }
    if (inSections != total)
        throw std::runtime_error("the patch changes the game program outside its sections, which is not supported");
    std::printf("[translation] main.dol: %zu changed bytes in %zu ranges of its data, no code\n", total, ranges);
    return lines;
}

}  // namespace

bool buildTranslation(Disc& us, const std::filesystem::path& outDir, const std::atomic<bool>& cancel,
                      const std::function<void(float)>& progress, std::string& error) {
    using port::vcdiff::Error;
    const std::filesystem::path out = port::longPath(outDir);
    std::error_code ec;
    try {
        std::filesystem::remove_all(out, ec);
        if (const char* name = port::dol::translatedDol(us.dol().data(), us.dol().size()))
            throw std::runtime_error(std::string("this USA disc image already contains the translation (") + name +
                                     "), so the patch is not needed");
        std::ifstream in(port::longPath(recomp::translation::patchFile()), std::ios::binary);
        if (!in) throw std::runtime_error("the patch file is missing; choose it again");
        Bytes patchBytes(std::istreambuf_iterator<char>(in), {});
        bool accented = port::install().translationAccents && accents::known(sha1Hex(patchBytes));
        port::vcdiff::Patch patch(std::move(patchBytes));
        patch.setSource(us.imageSize(),
                        [&](std::uint64_t off, std::uint8_t* dst, size_t len) { return us.readImage(off, dst, len); });

        std::uint8_t header[0x440];
        patch.read(0, header, sizeof(header));
        if (be32(header + 0x1C) != 0xC2339F3D || std::memcmp(header, "GLM", 3) != 0)
            throw std::runtime_error("the patch does not produce a Luigi's Mansion disc");
        const std::uint32_t dolAt = be32(header + 0x420), fstAt = be32(header + 0x424), fstSize = be32(header + 0x428);
        if (fstSize > kMaxFst) throw std::runtime_error("the patched disc's file table is not valid");
        Bytes fst(fstSize);
        patch.read(fstAt, fst.data(), fst.size());
        auto files = parseFst(fst);

        // (dolChanges wants the same section table, so the patched one is as long.)
        if (us.dol().size() < 0x100 || us.dol().size() > kMaxDol) throw std::runtime_error("the main.dol is not valid");
        Bytes dol(us.dol().size());
        patch.read(dolAt, dol.data(), dol.size());
        if (accented) accented = accents::applyToDol(dol);  // (the letters: without them the messages stay)
        std::string manifest = dolChanges(us.dol(), dol);

        std::filesystem::create_directories(out / "files");
        std::stable_sort(files.begin(), files.end(), [](const Entry& a, const Entry& b) { return a.offset < b.offset; });
        std::uint64_t all = 0, done = 0, kept = 0;
        for (const Entry& f : files) all += f.size;
        unsigned changed = 0;
        int corrected = 0;
        Bytes mine, theirs;
        for (const Entry& f : files) {
            if (cancel) throw std::runtime_error("cancelled");
            progress(all ? float(double(done) / double(all)) : 1.0f);
            done += f.size;
            if (f.size > patch.targetSize()) throw Error(Error::Kind::Corrupt, "the patched disc's file table is not valid");
            theirs.resize(f.size);
            patch.read(f.offset, theirs.data(), theirs.size());
            if (us.readFile(f.path.c_str(), mine) && mine == theirs) continue;
            if (accented) corrected += accents::applyToEvent(f.path, theirs);
            kept += theirs.size();
            if (theirs.size() > kMaxFile || kept > kMaxTotal) throw std::runtime_error("the patch changes too much of the disc");
            std::ofstream o(out / "files" / (std::to_string(changed) + ".bin"), std::ios::binary);
            o.write(reinterpret_cast<const char*>(theirs.data()), std::streamsize(theirs.size()));
            o.close();
            if (!o) throw std::runtime_error("the translated files could not be written to the data folder");
            manifest += "file " + std::to_string(changed++) + " " + std::to_string(theirs.size()) + " " + sha1Hex(theirs) + " " +
                        f.path + "\n";
            us.overrideFile(f.path, theirs);
        }
        std::ofstream m(out / "manifest.txt", std::ios::binary);
        m << manifest;
        m.close();
        if (!m) throw std::runtime_error("the translated files could not be written to the data folder");
        std::printf("[translation] %u of %zu disc files changed, %.1f MB\n", changed, files.size(), double(kept) / 1e6);
        if (accented) std::printf("[translation] accented letters added to %d messages\n", corrected);
        return true;
    } catch (const Error& e) {
        if (e.kind == Error::Kind::Source)
            error = std::string("The translation patch does not fit this USA disc image (") + e.what() +
                    "). Either the patch is for another game or release, or the disc image is modified or damaged. "
                    "It needs a complete, unmodified image (ISO or RVZ) of the USA disc, GLME01.";
        else
            error = std::string("The translation patch cannot be used: ") + e.what() + ".";
    } catch (const std::exception& e) {
        error = std::string("The translation could not be prepared: ") + e.what() + ".";
    }
    std::filesystem::remove_all(out, ec);
    return false;
}

}  // namespace setup
