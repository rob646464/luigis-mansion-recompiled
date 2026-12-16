#pragma once
// VCDIFF (RFC 3284) patch reader, as written by xdelta3 without secondary compression
// (docs/SETUP.md "Fan translations"). Original code from the RFC. The patch is untrusted input:
// every length and offset is checked, and nothing outside the buffers here is ever written.
//
// The target (a whole disc image) is never built: every window's position is known from the
// window headers, so read() decodes only the windows a range lies in. That also means unused
// space of a scrubbed disc image is never looked at.
#include <cstddef>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace port::vcdiff {

struct Error : std::runtime_error {
    enum class Kind {
        NotAPatch,    // no VCDIFF header
        Unsupported,  // valid VCDIFF this reader does not handle (secondary compression, ...)
        Corrupt,      // damaged or truncated patch
        Source,       // the source is not the file the patch was made for (checksum, size)
    };
    Error(Kind k, const std::string& what) : std::runtime_error(what), kind(k) {}
    Kind kind;
};

class Patch {
public:
    // Reads exactly `len` bytes of the source at `off`; false on failure.
    using Source = std::function<bool(std::uint64_t off, std::uint8_t* dst, std::size_t len)>;

    // Parses the headers of the whole patch (no window data is decoded). Throws Error.
    explicit Patch(std::vector<std::uint8_t> bytes);
    void setSource(std::uint64_t size, Source read);

    std::uint64_t targetSize() const { return targetSize_; }
    // Target bytes [off, off + len). Throws Error. Sequential reads decode each window once.
    void read(std::uint64_t off, std::uint8_t* dst, std::size_t len);

private:
    struct Window {
        std::uint64_t target;          // where its output goes
        std::uint32_t targetLen;
        std::uint64_t segPos;          // source segment
        std::uint32_t segLen;
        std::size_t data, inst, addr, end;  // sections in bytes_: [data, inst), [inst, addr), [addr, end)
        std::uint32_t adler;
    };
    void decode(const Window& w);

    std::vector<std::uint8_t> bytes_;
    std::vector<Window> windows_;
    std::uint64_t targetSize_ = 0, sourceSize_ = 0;
    Source source_;
    std::vector<std::uint8_t> segment_, out_;  // out_: decoded window `current_`
    std::size_t current_ = std::size_t(-1);
};

}  // namespace port::vcdiff
