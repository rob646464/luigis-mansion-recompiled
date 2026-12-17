#include "port/zip.h"

#include <algorithm>
#include <array>
#include <string_view>
#include <utility>

namespace port::zip {
namespace {

std::uint32_t le16(const std::uint8_t* p) { return std::uint32_t(p[0]) | std::uint32_t(p[1]) << 8; }
std::uint32_t le32(const std::uint8_t* p) { return le16(p) | le16(p + 2) << 16; }

std::uint32_t crc32(std::span<const std::uint8_t> data) {
    static const auto kTable = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; i++) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0);
            t[i] = c;
        }
        return t;
    }();
    std::uint32_t c = ~0u;
    for (const std::uint8_t b : data) c = kTable[(c ^ b) & 0xFF] ^ c >> 8;
    return ~c;
}

[[noreturn]] void damaged() { throw Error("the zip file is damaged"); }

// ---- Deflate (RFC 1951) --------------------------------------------------------------------
class Bits {
public:
    explicit Bits(std::span<const std::uint8_t> in) : in_(in) {}
    std::uint32_t bit() {
        if (!count_) {
            if (pos_ >= in_.size()) damaged();
            buffer_ = in_[pos_++];
            count_ = 8;
        }
        const std::uint32_t b = buffer_ & 1;
        buffer_ >>= 1;
        count_--;
        return b;
    }
    std::uint32_t take(unsigned n) {
        std::uint32_t v = 0;
        for (unsigned i = 0; i < n; i++) v |= bit() << i;
        return v;
    }
    // A stored block: byte-aligned, LEN, NLEN, bytes.
    std::span<const std::uint8_t> stored() {
        count_ = 0;
        if (in_.size() - pos_ < 4) damaged();
        const std::uint32_t len = le16(&in_[pos_]), check = le16(&in_[pos_ + 2]);
        pos_ += 4;
        if ((len ^ 0xFFFF) != check || len > in_.size() - pos_) damaged();
        const auto s = in_.subspan(pos_, len);
        pos_ += len;
        return s;
    }

private:
    std::span<const std::uint8_t> in_;
    std::size_t pos_ = 0;
    std::uint32_t buffer_ = 0;
    unsigned count_ = 0;
};

// Canonical Huffman code (lengths 0-15): symbols ordered by length and value.
class Code {
public:
    explicit Code(std::span<const std::uint8_t> lengths) : symbols_(lengths.size()) {
        for (const std::uint8_t l : lengths) counts_[l]++;
        counts_[0] = 0;
        int left = 1;
        std::array<std::uint16_t, 16> first{};
        for (std::size_t l = 1; l < 16; l++) {
            left = left * 2 - counts_[l];
            if (left < 0) damaged();  // more codes than this length can have
            first[l] = std::uint16_t(first[l - 1] + counts_[l - 1]);
        }
        for (std::size_t i = 0; i < lengths.size(); i++)
            if (lengths[i]) symbols_[first[lengths[i]]++] = std::uint16_t(i);
    }
    std::uint32_t next(Bits& in) const {
        int code = 0, first = 0, index = 0;
        for (std::size_t l = 1; l < 16; l++) {
            code |= int(in.bit());
            const int n = counts_[l];
            if (code - first < n) return symbols_[std::size_t(index + code - first)];
            index += n;
            first = (first + n) * 2;
            code *= 2;
        }
        damaged();
    }

private:
    std::array<std::uint16_t, 16> counts_{};
    std::vector<std::uint16_t> symbols_;
};

constexpr std::uint16_t kLenBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                        31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr std::uint8_t kLenBits[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr std::uint16_t kDistBase[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                         193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr std::uint8_t kDistBits[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                        6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

std::pair<Code, Code> dynamicCodes(Bits& in) {
    const std::uint32_t nLit = in.take(5) + 257, nDist = in.take(5) + 1, nLen = in.take(4) + 4;
    if (nLit > 286 || nDist > 30) damaged();
    static constexpr std::uint8_t kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    std::array<std::uint8_t, 19> small{};
    for (std::uint32_t i = 0; i < nLen; i++) small[kOrder[i]] = std::uint8_t(in.take(3));
    const Code lengths(small);
    std::array<std::uint8_t, 286 + 30> all{};
    for (std::uint32_t i = 0; i < nLit + nDist;) {
        const std::uint32_t s = lengths.next(in);
        if (s < 16) {
            all[i++] = std::uint8_t(s);
            continue;
        }
        if (s == 16 && !i) damaged();
        const std::uint8_t value = s == 16 ? all[i - 1] : std::uint8_t(0);
        const std::uint32_t n = s == 16 ? 3 + in.take(2) : s == 17 ? 3 + in.take(3) : 11 + in.take(7);
        if (n > nLit + nDist - i) damaged();
        for (std::uint32_t k = 0; k < n; k++) all[i++] = value;
    }
    const std::span<const std::uint8_t> a(all);
    return {Code(a.subspan(0, nLit)), Code(a.subspan(nLit, nDist))};
}

std::pair<Code, Code> fixedCodes() {
    std::array<std::uint8_t, 288> lit;
    for (std::size_t i = 0; i < lit.size(); i++) lit[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
    std::array<std::uint8_t, 30> dist;
    dist.fill(5);
    return {Code(lit), Code(dist)};
}

}  // namespace

std::vector<std::uint8_t> inflate(std::span<const std::uint8_t> data, std::size_t size) {
    std::vector<std::uint8_t> out;
    out.reserve(std::min<std::size_t>(size, data.size() * 4));  // (the claimed size may be a lie)
    Bits in(data);
    bool last = false;
    while (!last) {
        last = in.bit();
        const std::uint32_t type = in.take(2);
        if (type == 0) {
            const auto s = in.stored();
            if (s.size() > size - out.size()) damaged();
            out.insert(out.end(), s.begin(), s.end());
            continue;
        }
        if (type == 3) damaged();
        const auto codes = type == 1 ? fixedCodes() : dynamicCodes(in);
        for (;;) {
            const std::uint32_t s = codes.first.next(in);
            if (s == 256) break;
            if (s < 256) {
                if (out.size() >= size) damaged();
                out.push_back(std::uint8_t(s));
                continue;
            }
            if (s > 285) damaged();
            const std::size_t n = kLenBase[s - 257] + in.take(kLenBits[s - 257]);
            const std::uint32_t d = codes.second.next(in);
            if (d > 29) damaged();
            const std::size_t back = kDistBase[d] + in.take(kDistBits[d]);
            if (back > out.size() || n > size - out.size()) damaged();
            for (std::size_t i = 0; i < n; i++) out.push_back(out[out.size() - back]);
        }
    }
    if (out.size() != size) damaged();
    return out;
}

bool safePath(std::string& path) {
    std::replace(path.begin(), path.end(), '\\', '/');
    if (path.empty() || path.size() > 1024) return false;
    for (const char c : path)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F || c == ':') return false;
    for (std::size_t i = 0; i <= path.size();) {
        const std::size_t end = std::min(path.find('/', i), path.size());
        const std::string_view part(path.data() + i, end - i);
        if (part.empty() || part == "." || part == "..") return false;
        i = end + 1;
    }
    return true;
}

void Archive::readAt(std::uint64_t off, std::uint8_t* dst, std::size_t n) {
    if (off > size_ || n > size_ - off) damaged();
    in_.clear();
    in_.seekg(std::streamoff(off));
    in_.read(reinterpret_cast<char*>(dst), std::streamsize(n));
    if (std::size_t(in_.gcount()) != n) throw Error("the zip file could not be read");
}

Archive::Archive(const std::filesystem::path& file) : in_(file, std::ios::binary) {
    std::error_code ec;
    size_ = std::filesystem::file_size(file, ec);
    if (!in_ || ec) throw Error("the zip file could not be read");
    if (size_ < 22) throw Error("this is not a zip file");
    // The end record: at the end of the file, before a comment of up to 64 KB.
    std::vector<std::uint8_t> tail(std::size_t(std::min<std::uint64_t>(size_, 22 + 0xFFFF)));
    readAt(size_ - tail.size(), tail.data(), tail.size());
    std::size_t at = tail.size() - 22;
    while (le32(&tail[at]) != 0x06054B50 || at + 22 + le16(&tail[at + 20]) > tail.size())
        if (!at--) throw Error("this is not a zip file");
    const std::uint8_t* end = &tail[at];
    const std::uint64_t endPos = size_ - tail.size() + at;
    const std::uint32_t count = le16(end + 10), dirSize = le32(end + 12), dirAt = le32(end + 16);
    if (count == 0xFFFF || dirSize == 0xFFFFFFFF || dirAt == 0xFFFFFFFF) throw Error("zip64 files are not supported");
    if (le16(end + 4) || le16(end + 6) || le16(end + 8) != count) throw Error("split zip files are not supported");
    if (count > kMaxEntries) throw Error("the zip file holds too many files");
    if (dirAt > endPos || dirSize > endPos - dirAt) damaged();
    if (dirSize > (64u << 20)) throw Error("the zip file holds too many files");
    std::vector<std::uint8_t> dir(dirSize);
    readAt(dirAt, dir.data(), dir.size());
    std::uint64_t total = 0;
    std::size_t p = 0;
    for (std::uint32_t i = 0; i < count; i++) {
        if (dir.size() - p < 46 || le32(&dir[p]) != 0x02014B50) damaged();
        const std::uint8_t* h = &dir[p];
        const std::size_t nameLen = le16(h + 28), skip = nameLen + le16(h + 30) + le16(h + 32);
        if (skip > dir.size() - p - 46) damaged();
        Entry e;
        e.name.assign(reinterpret_cast<const char*>(h) + 46, nameLen);
        e.encrypted = le16(h + 8) & 1;
        e.method = le16(h + 10);
        e.crc = le32(h + 16);
        e.packed = le32(h + 20);
        e.size = le32(h + 24);
        e.header = le32(h + 42);
        const std::uint32_t madeBy = h[5], mode = le32(h + 38) >> 16;
        p += 46 + skip;
        const bool folder = !e.name.empty() && (e.name.back() == '/' || e.name.back() == '\\');
        if (folder) e.name.pop_back();
        if (!safePath(e.name)) throw Error("the zip file has an unsafe file name");
        // (made on Unix or macOS: the attributes hold the file type)
        if ((madeBy == 3 || madeBy == 19) && (mode & 0xF000) == 0xA000) throw Error("the zip file has links, which are not allowed");
        if (folder) continue;
        if (e.size > kMaxFile || (total += e.size) > kMaxTotal) throw Error("the zip file unpacks to too much data");
        entries_.push_back(std::move(e));
    }
}

std::vector<std::uint8_t> Archive::read(const Entry& e) {
    if (e.encrypted) throw Error("the zip file has a password");
    if (e.method != 0 && e.method != 8) throw Error("the zip file uses a compression other than Deflate; pack it again as a normal zip");
    std::uint8_t h[30];
    readAt(e.header, h, sizeof(h));
    if (le32(h) != 0x04034B50) damaged();
    const std::uint64_t at = e.header + 30 + le16(h + 26) + le16(h + 28);
    if (at > size_ || e.packed > size_ - at || (e.method == 0 && e.packed != e.size)) damaged();
    std::vector<std::uint8_t> data(std::size_t(e.packed));
    readAt(at, data.data(), data.size());
    if (e.method == 8) data = inflate(data, std::size_t(e.size));
    if (crc32(data) != e.crc) damaged();
    return data;
}

}  // namespace port::zip
