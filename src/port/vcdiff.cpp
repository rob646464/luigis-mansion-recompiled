#include "port/vcdiff.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace port::vcdiff {
namespace {

using Kind = Error::Kind;

// Limits for untrusted input. xdelta3 writes 8 MiB windows and source segments of up to 64 MiB;
// a GameCube disc is 1.36 GiB.
constexpr std::uint64_t kMaxWindow = 64u << 20, kMaxSegment = 256u << 20, kMaxTarget = 2ull << 30;

[[noreturn]] void corrupt() { throw Error(Kind::Corrupt, "the patch file is damaged or incomplete"); }

// Bounded cursor over [pos, end) of a buffer.
struct Cursor {
    const std::uint8_t* base;
    std::size_t pos, end;

    std::size_t left() const { return end - pos; }
    std::uint8_t u8() {
        if (pos >= end) corrupt();
        return base[pos++];
    }
    // Base-128 integer, most significant group first.
    std::uint64_t varint() {
        std::uint64_t v = 0;
        for (int i = 0; i < 9; i++) {  // 63 bits: cannot overflow
            const std::uint8_t b = u8();
            v = v << 7 | (b & 0x7F);
            if (!(b & 0x80)) return v;
        }
        corrupt();
    }
    const std::uint8_t* take(std::uint64_t n) {
        if (n > left()) corrupt();
        const std::uint8_t* p = base + pos;
        pos += std::size_t(n);
        return p;
    }
};

enum Op : std::uint8_t { Noop, Add, Run, Copy };
struct Inst {
    Op op;
    std::uint8_t size, mode;
};
using Code = std::array<Inst, 2>;

// The default instruction code table (RFC 3284 section 5.6).
std::array<Code, 256> makeTable() {
    std::array<Code, 256> t{};
    std::size_t n = 0;
    const Inst none{Noop, 0, 0};
    auto u = [](int v) { return std::uint8_t(v); };
    t[n++] = {{{Run, 0, 0}, none}};
    for (int s = 0; s <= 17; s++) t[n++] = {{{Add, u(s), 0}, none}};
    for (int m = 0; m < 9; m++) {
        t[n++] = {{{Copy, 0, u(m)}, none}};
        for (int s = 4; s <= 18; s++) t[n++] = {{{Copy, u(s), u(m)}, none}};
    }
    for (int m = 0; m < 6; m++)
        for (int a = 1; a <= 4; a++)
            for (int s = 4; s <= 6; s++) t[n++] = {{{Add, u(a), 0}, {Copy, u(s), u(m)}}};
    for (int m = 6; m < 9; m++)
        for (int a = 1; a <= 4; a++) t[n++] = {{{Add, u(a), 0}, {Copy, 4, u(m)}}};
    for (int m = 0; m < 9; m++) t[n++] = {{{Copy, 4, u(m)}, {Add, 1, 0}}};
    return t;
}

std::uint32_t adler32(const std::vector<std::uint8_t>& d) {
    std::uint32_t a = 1, b = 0;
    for (std::size_t i = 0; i < d.size();) {
        const std::size_t stop = std::min(d.size(), i + 5552);  // largest run without 32-bit overflow
        for (; i < stop; i++) {
            a += d[i];
            b += a;
        }
        a %= 65521;
        b %= 65521;
    }
    return b << 16 | a;
}

}  // namespace

Patch::Patch(std::vector<std::uint8_t> bytes) : bytes_(std::move(bytes)) {
    if (bytes_.size() < 5 || bytes_[0] != 0xD6 || bytes_[1] != 0xC3 || bytes_[2] != 0xC4)
        throw Error(Kind::NotAPatch, "this is not an xdelta (VCDIFF) patch");
    if (bytes_[3] != 0) throw Error(Kind::Unsupported, "this version of the xdelta format is not supported");
    Cursor c{bytes_.data(), 4, bytes_.size()};
    const std::uint8_t header = c.u8();
    if (header & 0x01)
        throw Error(Kind::Unsupported, "the patch uses secondary compression (made with xdelta3 -S), which is not supported");
    if (header & 0x02) throw Error(Kind::Unsupported, "the patch uses a custom code table, which is not supported");
    if (header & ~0x07) corrupt();
    if (header & 0x04) c.take(c.varint());  // application header (xdelta3: file names, a comment)
    while (c.left()) {
        Window w{};
        const std::uint8_t ind = c.u8();
        if (ind & ~0x07) corrupt();
        if (ind & 0x02) throw Error(Kind::Unsupported, "the patch copies from its own output (VCD_TARGET), which is not supported");
        if (ind & 0x01) {
            const std::uint64_t len = c.varint();
            w.segPos = c.varint();
            if (len > kMaxSegment || w.segPos > kMaxTarget) corrupt();
            w.segLen = std::uint32_t(len);
        }
        const std::uint64_t encoded = c.varint();
        if (encoded > c.left()) corrupt();
        const std::size_t end = c.pos + std::size_t(encoded);
        Cursor d{bytes_.data(), c.pos, end};
        const std::uint64_t target = d.varint();
        if (target > kMaxWindow || targetSize_ + target > kMaxTarget) corrupt();
        if (d.u8() != 0) throw Error(Kind::Unsupported, "the patch uses secondary compression, which is not supported");
        const std::uint64_t dataLen = d.varint(), instLen = d.varint(), addrLen = d.varint();
        if (!(ind & 0x04)) throw Error(Kind::Unsupported, "the patch has no checksums, so it cannot be verified");
        const std::uint8_t* a = d.take(4);
        w.adler = std::uint32_t(a[0]) << 24 | std::uint32_t(a[1]) << 16 | std::uint32_t(a[2]) << 8 | a[3];
        w.data = d.pos;
        d.take(dataLen);
        w.inst = d.pos;
        d.take(instLen);
        w.addr = d.pos;
        d.take(addrLen);
        w.end = d.pos;
        if (w.end != end) corrupt();
        w.target = targetSize_;
        w.targetLen = std::uint32_t(target);
        targetSize_ += target;
        if (w.targetLen) windows_.push_back(w);
        c.pos = end;
    }
    if (windows_.empty()) corrupt();
}

void Patch::setSource(std::uint64_t size, Source read) {
    sourceSize_ = size;
    source_ = std::move(read);
    current_ = std::size_t(-1);
}

void Patch::decode(const Window& w) {
    if (w.segPos + w.segLen > sourceSize_) throw Error(Kind::Source, "the patch was made for a larger file");
    segment_.resize(w.segLen);
    if (w.segLen && !source_(w.segPos, segment_.data(), w.segLen)) throw Error(Kind::Source, "the disc image could not be read");
    out_.clear();
    out_.reserve(w.targetLen);
    Cursor data{bytes_.data(), w.data, w.inst}, inst{bytes_.data(), w.inst, w.addr}, addr{bytes_.data(), w.addr, w.end};
    std::uint64_t recent[4] = {};
    std::array<std::uint64_t, 3 * 256> same{};
    unsigned nextNear = 0;
    static const std::array<Code, 256> table = makeTable();
    while (inst.left()) {
        for (const Inst& i : table[inst.u8()]) {
            if (i.op == Noop) continue;
            const std::uint64_t size = i.size ? i.size : inst.varint();
            if (size > w.targetLen - out_.size()) corrupt();
            if (i.op == Add) {
                const std::uint8_t* p = data.take(size);
                out_.insert(out_.end(), p, p + size);
            } else if (i.op == Run) {
                out_.insert(out_.end(), std::size_t(size), data.u8());
            } else {
                // An address in the source segment followed by the output so far.
                const std::uint64_t here = std::uint64_t(w.segLen) + out_.size();
                std::uint64_t a = 0;
                if (i.mode == 0) {
                    a = addr.varint();
                } else if (i.mode == 1) {
                    const std::uint64_t back = addr.varint();
                    if (back > here) corrupt();
                    a = here - back;
                } else if (i.mode < 6) {
                    a = recent[i.mode - 2] + addr.varint();  // < 2^29 + 2^63
                } else {
                    a = same[std::size_t(i.mode - 6) * 256 + addr.u8()];
                }
                if (a >= here) corrupt();
                recent[nextNear] = a;
                nextNear = (nextNear + 1) % 4;
                same[std::size_t(a % same.size())] = a;
                std::uint64_t left = size;
                if (a < w.segLen) {
                    const std::uint64_t n = std::min<std::uint64_t>(left, w.segLen - a);
                    out_.insert(out_.end(), segment_.data() + a, segment_.data() + a + n);
                    a += n;
                    left -= n;
                }
                // From the output itself: may overlap what is being written, so byte by byte.
                for (std::size_t from = std::size_t(a - w.segLen); left; left--) {
                    const std::uint8_t b = out_[from++];
                    out_.push_back(b);
                }
            }
        }
    }
    if (out_.size() != w.targetLen || data.left() || addr.left()) corrupt();
    if (adler32(out_) != w.adler) throw Error(Kind::Source, "checksum mismatch");
}

void Patch::read(std::uint64_t off, std::uint8_t* dst, std::size_t len) {
    if (off > targetSize_ || len > targetSize_ - off) corrupt();
    while (len) {
        auto it = std::upper_bound(windows_.begin(), windows_.end(), off,
                                   [](std::uint64_t o, const Window& w) { return o < w.target; });
        const std::size_t i = std::size_t(it - windows_.begin()) - 1;  // (windows_[0].target is 0)
        const Window& w = windows_[i];
        if (current_ != i) {
            current_ = std::size_t(-1);
            decode(w);
            current_ = i;
        }
        const std::size_t at = std::size_t(off - w.target), n = std::min(len, out_.size() - at);
        std::memcpy(dst, out_.data() + at, n);
        off += n;
        dst += n;
        len -= n;
    }
}

}  // namespace port::vcdiff
