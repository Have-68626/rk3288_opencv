#pragma once

#include "NamespaceCompat.h"

// Task 1.3b（P-CPP-05）：文件描述符的 RAII 守卫。
// POSIX 下用 ::close；Windows 下 NativeLog 走 _open 返回的 int fd，故关闭改用 ::_close
// （与 NativeLog.cpp 的 _WIN32 宏分支同语义），保证同一门面在两个平台都能编译。
#if defined(_WIN32)
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace vf_core {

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

    // Task 5c-1：静态打开工厂。POSIX 用 ::open、Windows 用 _open；flags/mode 语义与各平台
    // 原生接口一致（O_CREAT 时必须用三参重载）。本类是**唯一**允许直接调用原生 open 的包装作用域。
    static ScopedFd open(const char* path, int flags) noexcept {
#if defined(_WIN32)
        return ScopedFd(::_open(path, flags));
#else
        return ScopedFd(::open(path, flags));
#endif
    }
    static ScopedFd open(const char* path, int flags, int mode) noexcept {
#if defined(_WIN32)
        return ScopedFd(::_open(path, flags, mode));
#else
        return ScopedFd(::open(path, flags, mode));
#endif
    }

    void reset(int fd = -1) noexcept {
        if (fd != -1 && fd == fd_) return;  // 自重置：不得关闭仍被本守卫持有的句柄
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

    // Task 5c-1：交出所有权（不关闭），用于把 fd 存入以 uintptr_t 表达的长生命周期句柄
    // （如 StaticFileRoot 的根目录 fd）。调用方随后必须自行关闭。
    int release() noexcept {
        const int fd = fd_;
        fd_ = -1;
        return fd;
    }

private:
    int fd_ = -1;
};

}  // namespace vf_core
