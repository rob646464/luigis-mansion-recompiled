#include "setup/file_lock.h"

#include "port/install.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace setup {

#ifdef _WIN32
bool FileLock::take(const std::filesystem::path& file) {
    const HANDLE h = CreateFileW(port::longPath(file).c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    handle_ = reinterpret_cast<std::intptr_t>(h);
    return true;
}

FileLock::~FileLock() {
    if (handle_ != -1) CloseHandle(reinterpret_cast<HANDLE>(handle_));
}
#else
bool FileLock::take(const std::filesystem::path& file) {
    // (Not inherited by the compiler processes: O_CLOEXEC.)
    const int fd = open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return false;
    }
    handle_ = fd;
    return true;
}

FileLock::~FileLock() {
    if (handle_ != -1) close(int(handle_));
}
#endif

}  // namespace setup
