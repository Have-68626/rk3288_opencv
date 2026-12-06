#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <utility>

// 前置声明：本头不引入 Android 头，宿主测试可用替身函数注入计数。
struct ANativeWindow;

namespace vf_jni {

/**
 * 预览窗口的一次性引用守卫（持有 +1 引用）。
 *
 * acquire 成功时由 PreviewWindowHolder 完成 ANativeWindow_acquire；守卫析构时释放。
 * 移动构造/赋值不改变引用计数；release() 交出的指针不再由本守卫释放，调用方负责。
 */
class ScopedWindowRef {
public:
    using ReleaseFn = void (*)(ANativeWindow*);

    ScopedWindowRef() = default;
    ScopedWindowRef(ANativeWindow* win, ReleaseFn release) : win_(win), release_(release) {}
    ~ScopedWindowRef() { reset(); }

    ScopedWindowRef(const ScopedWindowRef&) = delete;
    ScopedWindowRef& operator=(const ScopedWindowRef&) = delete;

    ScopedWindowRef(ScopedWindowRef&& other) noexcept
        : win_(other.win_), release_(other.release_) {
        other.win_ = nullptr;
    }
    ScopedWindowRef& operator=(ScopedWindowRef&& other) noexcept {
        if (this != &other) {
            reset();
            win_ = other.win_;
            release_ = other.release_;
            other.win_ = nullptr;
        }
        return *this;
    }

    ANativeWindow* get() const noexcept { return win_; }
    explicit operator bool() const noexcept { return win_ != nullptr; }

    // 交出所有权：返回窗口指针且不再释放，调用方负责后续 release。
    ANativeWindow* release() noexcept {
        ANativeWindow* win = win_;
        win_ = nullptr;
        return win;
    }

    void reset() noexcept {
        if (win_ && release_) release_(win_);
        win_ = nullptr;
    }

private:
    ANativeWindow* win_ = nullptr;
    ReleaseFn release_ = nullptr;
};

/**
 * 预览窗口的唯一持有者（契约 #3）。
 *
 * 所有 Set/Get/Clear 路径都经本类：窗口指针的替换与释放只发生在 reset()/clear()，
 * 读取方通过 acquire() 拿带 +1 引用的守卫，避免持锁期间被替换成悬空指针。
 * 函数指针注入使宿主测试无需 Android 运行时即可验证引用计数与代次语义。
 */
class PreviewWindowHolder {
public:
    using AcquireFn = void (*)(ANativeWindow*);
    using ReleaseFn = void (*)(ANativeWindow*);

    PreviewWindowHolder(AcquireFn acquire, ReleaseFn release)
        : acquire_(acquire), release_(release) {}

    PreviewWindowHolder(const PreviewWindowHolder&) = delete;
    PreviewWindowHolder& operator=(const PreviewWindowHolder&) = delete;

    /**
     * 获取当前窗口的 +1 引用与代次快照；无窗口时返回空守卫。
     * outGen 可选，返回读取瞬间的代次（与窗口指针同锁读取，内容自洽）。
     */
    ScopedWindowRef acquire(uint64_t* outGen = nullptr) {
        std::lock_guard<std::mutex> lock(mu_);
        if (outGen) *outGen = generation_.load(std::memory_order_relaxed);
        if (window_ == nullptr) return {};
        if (acquire_) acquire_(window_);
        return ScopedWindowRef(window_, release_);
    }

    /**
     * 替换当前窗口（接管 newWin 的所有权），返回递增后的代次。
     * 旧窗口在此唯一释放；newWin 可为空（等价于“释放并置空”，代次仍递增，
     * 与旧实现 SetPreviewSurface(null) 的代次语义一致）。
     */
    uint64_t reset(ANativeWindow* newWin) {
        std::lock_guard<std::mutex> lock(mu_);
        ANativeWindow* old = window_;
        window_ = newWin;
        const uint64_t gen = generation_.fetch_add(1, std::memory_order_relaxed) + 1;
        if (old && release_) release_(old);
        return gen;
    }

    /**
     * 释放当前窗口并置空；代次不变（对应引擎停止/卸载路径，旧实现同样不递增代次）。
     */
    void clear() {
        std::lock_guard<std::mutex> lock(mu_);
        ANativeWindow* old = window_;
        window_ = nullptr;
        if (old && release_) release_(old);
    }

private:
    std::mutex mu_;
    ANativeWindow* window_ = nullptr;
    std::atomic<uint64_t> generation_{0};
    AcquireFn acquire_ = nullptr;
    ReleaseFn release_ = nullptr;
};

}  // namespace vf_jni

// M2-1 兼容桥：存量调用点继续使用 rk_jni，清理步再收口。
namespace rk_jni = vf_jni;
