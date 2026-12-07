#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include <atomic>
#include <thread>
#include <vector>

#include "PreviewWindowHolder.h"

namespace {

static std::string createTempFile() {
    auto tmp = std::filesystem::temp_directory_path();
    auto s = tmp.string() + "/rk_test_cleanup_" + std::to_string(std::rand());
    std::ofstream ofs(s);
    ofs << "test";
    ofs.close();
    return s;
}

// 测试替身：以指针身份区分「窗口」，用计数器代替 Android 引用计数。
struct FakeWindow {
    std::atomic<int> acquires{0};
    std::atomic<int> releases{0};
};

void fakeAcquire(ANativeWindow* win) {
    reinterpret_cast<FakeWindow*>(win)->acquires.fetch_add(1);
}

void fakeRelease(ANativeWindow* win) {
    reinterpret_cast<FakeWindow*>(win)->releases.fetch_add(1);
}

}  // namespace

bool test_cleanup_temp_file_removed() {
    auto p = createTempFile();
    if (!std::filesystem::exists(p)) return false;
    std::filesystem::remove(p);
    if (std::filesystem::exists(p)) return false;
    return true;
}

bool test_cleanup_temp_dir_created_and_removed() {
    auto base = std::filesystem::temp_directory_path();
    auto dir = base / ("rk_test_dir_" + std::to_string(std::rand()));
    std::filesystem::create_directories(dir);
    if (!std::filesystem::exists(dir)) return false;
    std::filesystem::remove_all(dir);
    if (std::filesystem::exists(dir)) return false;
    return true;
}

bool test_cleanup_file_write_and_read() {
    auto p = createTempFile();
    std::ifstream ifs(p);
    std::string content;
    ifs >> content;
    ifs.close();
    std::filesystem::remove(p);
    return content == "test";
}

// M1-3（契约 #3）：预览窗口单一持有者——每个窗口的 release 次数必须严格等于
// 1（holder 自身持有的引用）+ acquire 次数，且代次随 reset 严格递增。
bool test_preview_window_holder_single_release_owner() {
    FakeWindow winA;
    FakeWindow winB;
    vf_jni::PreviewWindowHolder holder(fakeAcquire, fakeRelease);
    ANativeWindow* a = reinterpret_cast<ANativeWindow*>(&winA);
    ANativeWindow* b = reinterpret_cast<ANativeWindow*>(&winB);

    const uint64_t gen1 = holder.reset(a);
    if (gen1 != 1) return false;
    {
        auto ref = holder.acquire();
        if (!ref || ref.get() != a) return false;
    }

    // 并发读：多线程同时 acquire/析构，计数必须与单线程一致（无双重释放）。
    std::atomic<bool> ok{true};
    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([&] {
            for (int k = 0; k < 200; ++k) {
                auto ref = holder.acquire();
                if (!ref || ref.get() != a) ok.store(false);
            }
        });
    }
    for (auto& t : threads) t.join();
    if (!ok.load()) return false;

    const uint64_t gen2 = holder.reset(b);
    if (gen2 != gen1 + 1) return false;
    {
        uint64_t gen = 0;
        auto ref = holder.acquire(&gen);
        if (!ref || ref.get() != b || gen != gen2) return false;
    }

    holder.clear();
    if (holder.acquire()) return false;  // clear 后无窗口

    const uint64_t gen3 = holder.reset(nullptr);
    if (gen3 != gen2 + 1) return false;

    if (winA.releases.load() != winA.acquires.load() + 1) return false;
    if (winB.releases.load() != winB.acquires.load() + 1) return false;
    return true;
}

// ScopedWindowRef 的移动不得造成双重释放；release() 交出的引用不释放。
bool test_preview_window_ref_move_and_release() {
    FakeWindow win;
    vf_jni::PreviewWindowHolder holder(fakeAcquire, fakeRelease);
    ANativeWindow* w = reinterpret_cast<ANativeWindow*>(&win);
    holder.reset(w);
    {
        auto ref = holder.acquire();
        if (!ref) return false;
        auto moved = std::move(ref);
        if (!moved || moved.get() != w) return false;
        ANativeWindow* raw = moved.release();
        if (raw != w || moved) return false;
        fakeRelease(raw);  // 模拟消费者自行释放交出的引用
    }
    holder.clear();
    const int acquires = win.acquires.load();
    const int releases = win.releases.load();
    return acquires == 1 && releases == 2;  // holder 持有 1 次 + acquire 1 次；两处各释放一次
}
