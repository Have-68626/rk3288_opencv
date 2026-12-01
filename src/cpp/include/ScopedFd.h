#pragma once

// Task 1.3b（P-CPP-05）：文件描述符的 RAII 守卫。
// POSIX 下用 ::close；Windows 下 NativeLog 走 _open 返回的 int fd，故关闭改用 ::_close
// （与 NativeLog.cpp 的 _WIN32 宏分支同语义），保证同一门面在两个平台都能编译。
#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

namespace rk_core {

class ScopedFd {
public:
    ScopedFd() noexcept = default;
    explicit ScopedFd(int fd) noexcept : fd_(fd) {}
    ~ScopedFd() { reset(); }

    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;

    ScopedFd(ScopedFd&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
    ScopedFd& operator=(ScopedFd&& other) noexcept {
        if (this != &other) {
            reset(other.fd_);
            other.fd_ = -1;
        }
        return *this;
    }

    int get() const noexcept { return fd_; }

    void reset(int fd = -1) noexcept {
        if (fd_ >= 0) {
#if defined(_WIN32)
            ::_close(fd_);
#else
            ::close(fd_);
#endif
        }
        fd_ = fd;
    }

    explicit operator bool() const noexcept { return fd_ >= 0; }

private:
    int fd_ = -1;
};

}  // namespace rk_core
