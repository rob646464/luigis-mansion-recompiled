#pragma once
// A file held open for this process alone. The system lets go of it however the process ends, so
// a cancelled or killed run never leaves a lock behind.
#include <cstdint>
#include <filesystem>

namespace setup {

class FileLock {
public:
    FileLock() = default;
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;
    ~FileLock();
    bool take(const std::filesystem::path& file);  // false: another process holds it

private:
    std::intptr_t handle_ = -1;
};

}  // namespace setup
