// The game's archive formats for setup (arc.h).
#include "setup/arc.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace setup::arc {
namespace {

constexpr std::uint32_t kMaxSize = 64u << 20;  // (the game's memory is 24 MB)

std::uint32_t be32(const Bytes& b, size_t o) {
    if (o + 4 > b.size()) throw std::runtime_error("truncated archive");
    return std::uint32_t(b[o]) << 24 | std::uint32_t(b[o + 1]) << 16 | std::uint32_t(b[o + 2]) << 8 | b[o + 3];
}
std::uint16_t be16(const Bytes& b, size_t o) {
    if (o + 2 > b.size()) throw std::runtime_error("truncated archive");
    return std::uint16_t(b[o] << 8 | b[o + 1]);
}
void put32(Bytes& b, size_t o, std::uint32_t v) {
    b[o] = std::uint8_t(v >> 24);
    b[o + 1] = std::uint8_t(v >> 16);
    b[o + 2] = std::uint8_t(v >> 8);
    b[o + 3] = std::uint8_t(v);
}

Bytes yay0(const Bytes& d) {
    const std::uint32_t size = be32(d, 4);
    if (size > kMaxSize) throw std::runtime_error("the compressed file is too large");
    std::uint32_t linkOff = be32(d, 8), chunkOff = be32(d, 12), maskOff = 16, mask = 0;
    int bits = 0;
    Bytes out;
    out.reserve(size);
    while (out.size() < size) {
        if (bits == 0) {
            mask = be32(d, maskOff);
            maskOff += 4;
            bits = 32;
        }
        if (mask & 0x80000000u) {
            if (chunkOff >= d.size()) throw std::runtime_error("bad Yay0 data");
            out.push_back(d[chunkOff++]);
        } else {
            const std::uint16_t link = be16(d, linkOff);
            linkOff += 2;
            const size_t dist = (link & 0xFFF) + 1u;
            size_t n = link >> 12;
            if (n == 0) {
                if (chunkOff >= d.size()) throw std::runtime_error("bad Yay0 data");
                n = d[chunkOff++] + 0x12u;
            } else {
                n += 2;
            }
            if (dist > out.size()) throw std::runtime_error("bad Yay0 back-reference");
            for (size_t i = 0; i < n; i++) out.push_back(out[out.size() - dist]);
        }
        mask <<= 1;
        bits--;
    }
    out.resize(size);
    return out;
}

Bytes yaz0(const Bytes& d) {
    const std::uint32_t size = be32(d, 4);
    if (size > kMaxSize) throw std::runtime_error("the compressed file is too large");
    Bytes out;
    out.reserve(size);
    size_t src = 16;
    while (out.size() < size) {
        if (src >= d.size()) throw std::runtime_error("bad Yaz0 data");
        const std::uint8_t code = d[src++];
        for (int bit = 0; bit < 8 && out.size() < size; bit++) {
            if (code & (0x80 >> bit)) {
                if (src >= d.size()) throw std::runtime_error("bad Yaz0 data");
                out.push_back(d[src++]);
            } else {
                if (src + 1 >= d.size()) throw std::runtime_error("bad Yaz0 data");
                const std::uint8_t b1 = d[src], b2 = d[src + 1];
                src += 2;
                const size_t dist = (size_t(b1 & 0xF) << 8 | b2) + 1;
                size_t n = b1 >> 4;
                if (n == 0) {
                    if (src >= d.size()) throw std::runtime_error("bad Yaz0 data");
                    n = d[src++] + 0x12u;
                } else {
                    n += 2;
                }
                if (dist > out.size()) throw std::runtime_error("bad Yaz0 back-reference");
                for (size_t i = 0; i < n; i++) out.push_back(out[out.size() - dist]);
            }
        }
    }
    return out;
}

}  // namespace

Bytes decompress(const Bytes& d) {
    if (d.size() >= 16 && std::memcmp(d.data(), "Yay0", 4) == 0) return yay0(d);
    if (d.size() >= 16 && std::memcmp(d.data(), "Yaz0", 4) == 0) return yaz0(d);
    return d;
}

// A valid Yay0 stream made only of literal bytes (what tools/hidden_mansion_data.py writes).
Bytes yay0Store(const Bytes& data) {
    const std::uint32_t nwords = std::uint32_t((data.size() + 31) / 32);
    const std::uint32_t linkOff = 16 + 4 * nwords;
    Bytes out(16 + 4 * size_t(nwords));
    std::memcpy(out.data(), "Yay0", 4);
    put32(out, 4, std::uint32_t(data.size()));
    put32(out, 8, linkOff);
    put32(out, 12, linkOff);
    for (std::uint32_t i = 0; i < nwords; i++) put32(out, 16 + 4 * i, 0xFFFFFFFFu);
    out.insert(out.end(), data.begin(), data.end());
    return out;
}

// Every file in an uncompressed RARC archive: path -> entry.
std::map<std::string, RarcEntry> rarcFiles(const Bytes& arc) {
    if (arc.size() < 0x40 || std::memcmp(arc.data(), "RARC", 4) != 0) throw std::runtime_error("not a RARC archive");
    const size_t info = 0x20;
    const size_t nodeOff = be32(arc, info + 4) + info;
    const size_t entryOff = be32(arc, info + 12) + info;
    const size_t strOff = be32(arc, info + 20) + info;
    auto name = [&](size_t off) {
        std::string s;
        for (size_t i = strOff + off; i < arc.size() && arc[i]; i++) {
            if (s.size() >= 255) throw std::runtime_error("bad name in the archive");
            s += char(arc[i]);
        }
        return s;
    };
    std::map<std::string, RarcEntry> files;
    int depth = 0;
    size_t entries = 0;  // (a damaged archive can list directories inside each other many times)
    auto walk = [&](auto& self, std::uint32_t node, const std::string& prefix) -> void {
        if (++depth > 64) throw std::runtime_error("RARC directory loop");
        const size_t n = nodeOff + size_t(node) * 16;
        const std::uint16_t count = be16(arc, n + 10);
        const std::uint32_t first = be32(arc, n + 12);
        for (std::uint32_t i = first; i < first + count; i++) {
            if (++entries > 65536) throw std::runtime_error("RARC directory loop");
            const size_t e = entryOff + size_t(i) * 20;
            const std::uint32_t flagsName = be32(arc, e + 4);
            const std::uint32_t a = be32(arc, e + 8), size = be32(arc, e + 12);
            const std::string ename = name(flagsName & 0xFFFFFF);
            if (ename == "." || ename == "..") continue;
            if ((flagsName >> 24) & 0x02) self(self, a, prefix + ename + "/");
            else files[prefix + ename] = {e, std::uint8_t(flagsName >> 24), a, size};
        }
        --depth;
    };
    walk(walk, 0, "");
    return files;
}

Bytes member(const Bytes& arc, const RarcEntry& e) {
    const size_t dataOff = be32(arc, 0x0C) + 0x20;
    if (dataOff + e.dataRel + e.size > arc.size()) throw std::runtime_error("RARC member out of range");
    return Bytes(arc.begin() + std::ptrdiff_t(dataOff + e.dataRel), arc.begin() + std::ptrdiff_t(dataOff + e.dataRel + e.size));
}

// Copy of a RARC archive with one file's contents replaced: the new data is appended to
// the data section; directory/entry/string tables stay, so ids and names are stable.
Bytes rarcReplace(const Bytes& arc, const RarcEntry& target, const Bytes& data) {
    const size_t dataOff = be32(arc, 0x0C) + 0x20;
    const std::uint32_t dataLen = be32(arc, 0x10), mram = be32(arc, 0x14), aram = be32(arc, 0x18);
    if (data.size() > kMaxSize || target.entryOffset + 20 > arc.size()) throw std::runtime_error("RARC member out of range");
    if (dataOff + dataLen > arc.size()) throw std::runtime_error("RARC data out of range");
    Bytes out(arc.begin(), arc.begin() + std::ptrdiff_t(dataOff + dataLen));
    out.resize(out.size() + ((32 - out.size() % 32) % 32), 0);
    const std::uint32_t newRel = std::uint32_t(out.size() - dataOff);
    out.insert(out.end(), data.begin(), data.end());
    out.resize(out.size() + ((32 - out.size() % 32) % 32), 0);
    const std::uint32_t grow = std::uint32_t(out.size() - (dataOff + dataLen));
    put32(out, target.entryOffset + 8, newRel);
    put32(out, target.entryOffset + 12, std::uint32_t(data.size()));
    put32(out, 0x04, std::uint32_t(out.size()));
    put32(out, 0x10, dataLen + grow);
    if (target.flags & 0x10) put32(out, 0x14, mram + grow);       // preloaded to main RAM
    else if (target.flags & 0x20) put32(out, 0x18, aram + grow);  // preloaded to ARAM
    return out;
}

Bytes rarcRepack(const Bytes& arc, const std::map<std::string, Bytes>& changes) {
    const auto files = rarcFiles(arc);
    const size_t dataOff = be32(arc, 0x0C) + 0x20;
    if (dataOff > arc.size()) throw std::runtime_error("RARC data out of range");
    std::vector<std::pair<const std::string*, const RarcEntry*>> order;
    for (const auto& [name, e] : files) order.emplace_back(&name, &e);
    std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) {
        return std::pair(a.second->dataRel, a.second->entryOffset) < std::pair(b.second->dataRel, b.second->entryOffset);
    });
    Bytes out(arc.begin(), arc.begin() + std::ptrdiff_t(dataOff));
    std::uint32_t mram = 0, aram = 0;
    for (const auto& [name, e] : order) {
        const auto change = changes.find(*name);
        const Bytes data = change != changes.end() ? change->second : member(arc, *e);
        const size_t rel = out.size() - dataOff, padded = (data.size() + 31) & ~size_t(31);
        if (padded > kMaxSize || rel + padded > kMaxSize) throw std::runtime_error("the archive is too large");
        out.insert(out.end(), data.begin(), data.end());
        out.resize(dataOff + rel + padded, 0);
        put32(out, e->entryOffset + 8, std::uint32_t(rel));
        put32(out, e->entryOffset + 12, std::uint32_t(data.size()));
        if (e->flags & 0x10) mram += std::uint32_t(padded);       // preloaded to main RAM
        else if (e->flags & 0x20) aram += std::uint32_t(padded);  // preloaded to ARAM
    }
    put32(out, 0x04, std::uint32_t(out.size()));
    put32(out, 0x10, std::uint32_t(out.size() - dataOff));
    put32(out, 0x14, mram);
    put32(out, 0x18, aram);
    return out;
}

}  // namespace setup::arc
