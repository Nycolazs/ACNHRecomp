#include "save_lock.h"

#include <chrono>
#include <filesystem>
#include <system_error>
#include <thread>

#include "save_storage.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace nx {

SaveLock::Result SaveLock::take(const std::string& data_root, bool shared, int wait_ms) {
    release();
    std::error_code ec;
    const std::filesystem::path user = save_storage::user_dir(data_root), file = user / "save.lock";
    std::filesystem::create_directories(user, ec);
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
#if defined(_WIN32)
    const HANDLE h = CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                 OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);  // not inherited
    if (h == INVALID_HANDLE_VALUE) return Result::Unsupported;
#else
    const int fd = open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return Result::Unsupported;
#endif
    for (;;) {
#if defined(_WIN32)
        OVERLAPPED at{};
        const DWORD flags = LOCKFILE_FAIL_IMMEDIATELY | (shared ? 0 : LOCKFILE_EXCLUSIVE_LOCK);
        if (LockFileEx(h, flags, 0, 1, 0, &at)) return handle_ = reinterpret_cast<intptr_t>(h), Result::Held;
        const DWORD e = GetLastError();
        const bool busy = e == ERROR_LOCK_VIOLATION || e == ERROR_IO_PENDING;
#else
        if (flock(fd, (shared ? LOCK_SH : LOCK_EX) | LOCK_NB) == 0) return handle_ = fd, Result::Held;
        if (errno == EINTR) continue;
        const bool busy = errno == EWOULDBLOCK;
#endif
        if (!busy || std::chrono::steady_clock::now() >= end) {
#if defined(_WIN32)
            CloseHandle(h);
#else
            close(fd);
#endif
            return busy ? Result::Busy : Result::Unsupported;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

void SaveLock::release() {
    if (handle_ == -1) return;
#if defined(_WIN32)
    CloseHandle(reinterpret_cast<HANDLE>(handle_));
#else
    close(int(handle_));
#endif
    handle_ = -1;
}

}  // namespace nx
