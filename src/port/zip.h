#pragma once
// Zip reader for mods (docs/MODS.md): stored and deflated files. Original code from PKWARE's
// APPNOTE and RFC 1951. The file is untrusted input: every length and offset is checked, entry
// count and sizes are limited, and nothing is ever written to disk from here.
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace port::zip {

struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

constexpr std::size_t kMaxEntries = 20000;
constexpr std::uint64_t kMaxFile = 256u << 20, kMaxTotal = 1u << 30;  // unpacked

// Turns '\' into '/' and says whether the path is a plain relative one: no "..", ".", empty part,
// drive or stream (':'), leading '/', or control character.
bool safePath(std::string& path);

struct Entry {
    std::string name;  // safePath()
    std::uint64_t size = 0, packed = 0, header = 0;
    std::uint32_t crc = 0, method = 0;
    bool encrypted = false;
};

class Archive {
public:
    explicit Archive(const std::filesystem::path& file);  // reads the list of files; throws Error
    // Regular files only: folders are left out, links and unsafe names refuse the whole zip.
    const std::vector<Entry>& entries() const { return entries_; }
    std::vector<std::uint8_t> read(const Entry& e);  // checks size and CRC-32; throws Error

private:
    void readAt(std::uint64_t off, std::uint8_t* dst, std::size_t n);
    std::ifstream in_;
    std::uint64_t size_ = 0;
    std::vector<Entry> entries_;
};

// Raw deflate data that unpacks to exactly `size` bytes. Throws Error.
std::vector<std::uint8_t> inflate(std::span<const std::uint8_t> in, std::size_t size);

}  // namespace port::zip
