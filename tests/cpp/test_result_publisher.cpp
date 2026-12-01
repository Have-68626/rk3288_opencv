#include <atomic>
#include <chrono>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include "pipeline/ResultPublisher.h"

bool test_publisher_distinguishes_pending_identity_from_auth_failure() {
    pipeline::TrackConfig cfg;
    cfg.stableFrames = 1;
    pipeline::TrackCoordinator coordinator(cfg);
    pipeline::DetectedFace face;
    face.bbox = cv::Rect(10, 10, 80, 80);
    face.identityId = "registered";
    face.isAuthenticated = true;
    face.confidence = 0.9f;
    pipeline::ResultPublisher publisher;
    std::string message;
    publisher.setCallback([&](const std::string& text) { message = text; });
    const auto publish = [&](long long timestamp) {
        pipeline::FrameOutcome outcome;
        outcome.tracks = coordinator.update({face}, timestamp, true);
        outcome.events.push_back({"", "", timestamp});
        publisher.publish(std::move(outcome));
    };
    publish(20000);
    if (message != "RECOGNIZING") {
        std::cerr << "[pending_identity] 身份累计第1次应报告识别中，实际=" << message << std::endl;
        return false;
    }
    publish(20100);
    publish(20200);
    if (message.find("VERIFIED registered") != 0) return false;
    face.isAuthenticated = false;
    publish(20300);
    return message == "AUTH_FAIL Unknown";
}

bool test_publisher_emits_no_face_on_empty_tracks() {
    pipeline::ResultPublisher pub;
    std::string lastMsg;
    pub.setCallback([&](const std::string& msg) { lastMsg = msg; });

    long long now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();

    pipeline::FrameOutcome outcome;
    pipeline::DomainEvent ev;
    ev.timestampMs = now;
    outcome.events.push_back(ev);
    // outcome.tracks is empty by default

    pub.publish(std::move(outcome));
    // 假绿根因：原用 assert()，Release 下定义 NDEBUG 时 assert 被编译为空，
    // 断言永不执行、函数无条件 return true → 产品行为错误时 CTest 仍返回 0。
    // 改为显式判断 + return false，NDEBUG 无关，Release 下失败必返回非零。
    if (lastMsg != "NO_FACE") {
        std::cerr << "publisher: expected NO_FACE, got \"" << lastMsg << "\"" << std::endl;
        return false;
    }
    return true;
}

bool test_publisher_throttles_repeated_calls() {
    pipeline::ResultPublisher pub;
    int count = 0;
    pub.setCallback([&](const std::string&) { count++; });

    long long now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();

    // 连续两次相同状态（无人脸）应在节流窗口内只触发一次
    pipeline::FrameOutcome outcome;
    pipeline::DomainEvent ev;
    ev.timestampMs = now;
    outcome.events.push_back(ev);

    pub.publish(std::move(outcome));
    // 第二次，重建 outcome（同时间戳）→ 应被节流
    pipeline::FrameOutcome outcome2;
    pipeline::DomainEvent ev2;
    ev2.timestampMs = now;
    outcome2.events.push_back(ev2);
    pub.publish(std::move(outcome2));

    // 同 NDEBUG 假绿根因：原 assert(count == 1) 在 Release 下被移除。
    // 显式判断保证 Release 下产品节流行为错误时 CTest 返回非零。
    if (count != 1) {
        std::cerr << "publisher: throttle expected 1 callback, got " << count << std::endl;
        return false;
    }
    return true;
}

bool test_publisher_concurrent_set_and_publish() {
    // 并发换回调与发布：writer 高频 setCallback 替换回调，reader 高频 publish 触发回调。
    // 修复前 callback_ 无锁，setCallback 的 move 赋值与 publish 读+调用并发 →
    // data race：读到半写回调而丢失（判空 false）或调用到已析构回调（UAF）。
    // 修复后 publish 锁内复制回调快照、锁外调用，每次触发发布必然调用一次完整回调。
    pipeline::ResultPublisher pub;
    auto calls = std::make_shared<std::atomic<long long>>(0);
    auto badMsgs = std::make_shared<std::atomic<long long>>(0);

    std::atomic<bool> stop{false};
    std::atomic<bool> callbackReady{false};
    std::atomic<long long> published{0};

    std::thread writer([&] {
        auto c = calls;
        auto b = badMsgs;
        pub.setCallback([c, b](const std::string& msg) {
            c->fetch_add(1);
            if (msg != "NO_FACE") b->fetch_add(1);
        });
        callbackReady.store(true);  // 首次回调就绪后再启动 reader，排除开头空回调窗口
        while (!stop.load()) {
            pub.setCallback([c, b](const std::string& msg) {
                c->fetch_add(1);
                if (msg != "NO_FACE") b->fetch_add(1);
            });
        }
    });

    std::thread reader([&] {
        while (!callbackReady.load()) std::this_thread::yield();
        long long ts = 100000;
        while (!stop.load()) {
            pipeline::FrameOutcome outcome;
            pipeline::DomainEvent ev;
            ev.type = "NO_FACE";
            ev.timestampMs = ts += 3000;  // 递增 3s 绕过 2s 节流窗口，确保每次触发回调
            outcome.events.push_back(ev);
            pub.publish(std::move(outcome));
            published.fetch_add(1);
        }
    });

    const auto start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < std::chrono::milliseconds(600)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    stop = true;
    writer.join();
    reader.join();

    // 修复后：每次触发发布恰好调用一次完整回调（锁内快照，无丢失/撕裂）
    return published.load() > 0 && calls->load() == published.load() && badMsgs->load() == 0;
}

// Task 1.2.3（P-CPP-08）：首帧必须发出（0 哨兵不得吞帧，开机/容器启动不足 2000ms 也成立），
// 节流窗口按传入的单调时间戳计算。
bool test_publisher_monotonic_first_frame_emits() {
    pipeline::ResultPublisher pub;
    std::vector<std::string> msgs;
    pub.setCallback([&](const std::string& msg) { msgs.push_back(msg); });
    const auto publishAt = [&](long long ts) {
        pipeline::FrameOutcome outcome;
        outcome.events.push_back({"", "", ts});
        pub.publish(std::move(outcome));
    };
    publishAt(100);   // 首帧：按 now-0>2000 判据会被吞掉，hasLast* 保证发出
    publishAt(200);   // 窗口内：节流
    publishAt(2300);  // 超过 2000ms：再次发出
    if (msgs.size() != 2 || msgs[0] != "NO_FACE" || msgs[1] != "NO_FACE") {
        std::cerr << "publisher: monotonic first frame expected 2 NO_FACE, got " << msgs.size() << std::endl;
        return false;
    }
    return true;
}
