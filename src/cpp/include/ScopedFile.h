#pragma once

#include "NamespaceCompat.h"

#include <cstdio>

namespace vf_core {

// Task 1.3b（P-CPP-03）：std::FILE* 的 RAII 守卫。
// 禁用拷贝、支持移动；析构与 reset 关闭非空句柄，避免裸 fopen/fclose 配对遗漏。
class ScopedFile {
public:
    ScopedFile() noexcept = default;
    explicit ScopedFile(std::FILE* fp) noexcept : fp_(fp) {}
    ~ScopedFile() { reset(); }

    ScopedFile(const ScopedFile&) = delete;
    ScopedFile& operator=(const ScopedFile&) = delete;

    ScopedFile(ScopedFile&& other) noexcept : fp_(other.fp_) { other.fp_ = nullptr; }
    ScopedFile& operator=(ScopedFile&& other) noexcept {
        if (this != &other) {
            reset(other.fp_);
            other.fp_ = nullptr;
        }
        return *this;
    }

    std::FILE* get() const noexcept { return fp_; }

    // Task 5c-1：静态打开工厂。本类是**唯一**允许直接调用 std::fopen 的包装作用域；
    // 其余调用点须经该工厂，使 `scripts/testing/raii.py` 的裸 fopen/fclose 扫描可收敛到 0。
    static ScopedFile open(const char* path, const char* mode) noexcept {
        return ScopedFile(std::fopen(path, mode));
    }

    void reset(std::FILE* fp = nullptr) noexcept {
        if (fp && fp == fp_) return;  // 自重置：不得关闭仍被本守卫持有的文件
        if (fp_) std::fclose(fp_);
        fp_ = fp;
    }

    explicit operator bool() const noexcept { return fp_ != nullptr; }

private:
    std::FILE* fp_ = nullptr;
};

}  // namespace vf_core
