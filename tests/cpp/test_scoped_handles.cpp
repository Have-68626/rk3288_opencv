#include <gtest/gtest.h>

#include "ScopedFd.h"
#include "ScopedFile.h"

#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace {

std::string tempPath() {
    static const std::string path =
        (std::filesystem::temp_directory_path() / "rk_scoped_handles_test.tmp").string();
    return path;
}

void ensureTempFile() {
    std::ofstream out(tempPath(), std::ios::binary | std::ios::trunc);
    out << "x";
}

bool fdIsClosed(int fd) {
    errno = 0;
#ifdef _WIN32
    // _get_osfhandle 对已关闭的 fd 会触发 CRT invalid parameter handler（默认终止进程）。
    struct HandlerGuard {
        static void ignore(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, std::uintptr_t) {}
        _invalid_parameter_handler old = _set_invalid_parameter_handler(&HandlerGuard::ignore);
        ~HandlerGuard() { _set_invalid_parameter_handler(old); }
    } guard;
    return ::_get_osfhandle(fd) == -1 && errno == EBADF;
#else
    return ::fcntl(fd, F_GETFD) == -1 && errno == EBADF;
#endif
}

void closeRaw(int fd) {
#ifdef _WIN32
    ::_close(fd);
#else
    ::close(fd);
#endif
}

TEST(ScopedFd, OpenFailureReturnsEmptyGuard) {
    const auto guard = vf_core::ScopedFd::open("/definitely/not/a/real/path", O_RDONLY);
    EXPECT_FALSE(guard);
    EXPECT_EQ(guard.get(), -1);
}

TEST(ScopedFd, MoveAssignmentClosesPreviousHandle) {
    ensureTempFile();
    vf_core::ScopedFd first = vf_core::ScopedFd::open(tempPath().c_str(), O_RDONLY);
    vf_core::ScopedFd second = vf_core::ScopedFd::open(tempPath().c_str(), O_RDONLY);
    ASSERT_TRUE(first);
    ASSERT_TRUE(second);
    const int oldFd = first.get();
    const int movedFd = second.get();
    first = std::move(second);
    EXPECT_TRUE(first);
    EXPECT_EQ(first.get(), movedFd);
    EXPECT_EQ(second.get(), -1);
    EXPECT_TRUE(fdIsClosed(oldFd));
}

TEST(ScopedFd, ReleaseTransfersOwnershipWithoutClosing) {
    ensureTempFile();
    vf_core::ScopedFd guard = vf_core::ScopedFd::open(tempPath().c_str(), O_RDONLY);
    ASSERT_TRUE(guard);
    const int fd = guard.release();
    EXPECT_FALSE(guard);
    EXPECT_FALSE(fdIsClosed(fd));
    closeRaw(fd);
}

TEST(ScopedFd, ResetClosesHandle) {
    ensureTempFile();
    vf_core::ScopedFd guard = vf_core::ScopedFd::open(tempPath().c_str(), O_RDONLY);
    ASSERT_TRUE(guard);
    const int fd = guard.get();
    guard.reset();
    EXPECT_FALSE(guard);
    EXPECT_TRUE(fdIsClosed(fd));
}

TEST(ScopedFile, OpenFailureReturnsEmptyGuard) {
    const auto guard = vf_core::ScopedFile::open("/definitely/not/a/real/path", "rb");
    EXPECT_FALSE(guard);
    EXPECT_EQ(guard.get(), nullptr);
}

TEST(ScopedFile, MoveAssignmentClosesPreviousFile) {
    ensureTempFile();
    vf_core::ScopedFile first = vf_core::ScopedFile::open(tempPath().c_str(), "rb");
    vf_core::ScopedFile second = vf_core::ScopedFile::open(tempPath().c_str(), "rb");
    ASSERT_TRUE(first);
    ASSERT_TRUE(second);
    const int oldFd = ::fileno(first.get());
    std::FILE* moved = second.get();
    first = std::move(second);
    EXPECT_EQ(first.get(), moved);
    EXPECT_EQ(second.get(), nullptr);
    EXPECT_TRUE(fdIsClosed(oldFd));
}

TEST(ScopedFile, ResetClosesFile) {
    ensureTempFile();
    vf_core::ScopedFile guard = vf_core::ScopedFile::open(tempPath().c_str(), "rb");
    ASSERT_TRUE(guard);
    const int fd = ::fileno(guard.get());
    guard.reset();
    EXPECT_FALSE(guard);
    EXPECT_TRUE(fdIsClosed(fd));
}

TEST(ScopedFd, ResetToSameHandleKeepsItOpen) {
    ensureTempFile();
    vf_core::ScopedFd guard = vf_core::ScopedFd::open(tempPath().c_str(), O_RDONLY);
    ASSERT_TRUE(guard);
    const int fd = guard.get();
    guard.reset(fd);
    EXPECT_TRUE(guard);
    EXPECT_EQ(guard.get(), fd);
    EXPECT_FALSE(fdIsClosed(fd));
}

TEST(ScopedFile, ResetToSameFileKeepsItOpen) {
    ensureTempFile();
    vf_core::ScopedFile guard = vf_core::ScopedFile::open(tempPath().c_str(), "rb");
    ASSERT_TRUE(guard);
    std::FILE* fp = guard.get();
    guard.reset(fp);
    EXPECT_TRUE(guard);
    EXPECT_EQ(guard.get(), fp);
    EXPECT_FALSE(fdIsClosed(::fileno(fp)));
}

}  // namespace
