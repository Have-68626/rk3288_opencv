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
    long long clockMs = 20000;
    publisher.setNowFnForTest([&] { return clockMs; });
    const auto publish = [&](long long timestamp) {
        clockMs = timestamp;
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

    pipeline::FrameOutcome outcome;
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
    const long long now = 1000;
    pub.setNowFnForTest([&] { return now; });

    // 连续两次相同状态（无人脸）应在节流窗口内只触发一次
    pipeline::FrameOutcome outcome;
    pub.publish(std::move(outcome));
    // 第二次，重建 outcome（同时间戳）→ 应被节流
    pipeline::FrameOutcome outcome2;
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
    std::atomic<long long> clock{100000};
    pub.setNowFnForTest([&] { return clock.fetch_add(3000); });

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
        while (!stop.load()) {
            pipeline::FrameOutcome outcome;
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
bool test_publisher_monotonic_first_frame_emits() {    pipeline::ResultPublisher pub;
    std::vector<std::string> msgs;
    pub.setCallback([&](const std::string& msg) { msgs.push_back(msg); });
    long long clockMs = 0;
    pub.setNowFnForTest([&] { return clockMs; });
    const auto publishAt = [&](long long ts) {
        clockMs = ts;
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

// M1-2（契约 #2）：绘制命令由发布端惰性应用在 getRenderFrame 的副本上；
// 同 seq 不重复返回；新一帧（无命令）不得继承上一帧的像素绘制。
bool test_publisher_applies_draw_commands_on_get_render_frame() {
    pipeline::ResultPublisher pub;
    // M3-3：发布时按「消费端活跃窗口」决定是否保存整帧；本测试聚焦惰性合成，强制活跃。
    pub.setPreviewConsumerActiveForTest(true);
    pipeline::FrameOutcome outcome;
    outcome.renderFrame = cv::Mat(120, 480, CV_8UC3, cv::Scalar(10, 10, 10));
    pipeline::DrawCommand rect;
    rect.kind = pipeline::DrawCommand::Kind::Rect;
    rect.rect = cv::Rect(100, 20, 100, 80);
    rect.bgrColor = {{0, 255, 0}};
    rect.thickness = 3;
    outcome.drawCommands.push_back(rect);
    pub.publish(std::move(outcome));

    cv::Mat out;
    uint64_t seq = 0;
    if (!pub.getRenderFrame(out, seq)) {
        std::cerr << "publisher: draw commands frame not returned" << std::endl;
        return false;
    }
    const cv::Vec3b border = out.at<cv::Vec3b>(20, 150);
    if (border[1] != 255 || border[0] != 0 || border[2] != 0) {
        std::cerr << "publisher: draw command not applied on returned copy, pixel="
                  << int(border[0]) << "," << int(border[1]) << "," << int(border[2]) << std::endl;
        return false;
    }
    // 同 seq 再取必须返回 false（惰性合成不得改变帧序号语义）。
    cv::Mat again;
    const uint64_t sameSeq = seq;
    if (pub.getRenderFrame(again, seq) || seq != sameSeq) {
        std::cerr << "publisher: same seq must not be returned twice" << std::endl;
        return false;
    }
    // 下一帧无命令：新帧不得继承上一帧的绘制。
    pipeline::FrameOutcome clean;
    clean.renderFrame = cv::Mat(120, 480, CV_8UC3, cv::Scalar(10, 10, 10));
    pub.publish(std::move(clean));
    cv::Mat next;
    if (!pub.getRenderFrame(next, seq)) return false;
    const cv::Vec3b cleanPixel = next.at<cv::Vec3b>(20, 150);
    if (cleanPixel[0] != 10 || cleanPixel[1] != 10 || cleanPixel[2] != 10) {
        std::cerr << "publisher: stale draw commands leaked into next frame" << std::endl;
        return false;
    }
    return true;
}

// M3-3：无活跃渲染消费端时发布器不保存整帧与绘制命令；活跃时保存，
// 绘制命令只在 getRenderFrame 返回副本时应用一次（同 seq 不重复应用）。
bool test_publisher_drops_render_frame_without_active_consumer() {
    pipeline::ResultPublisher pub;
    pub.setPreviewConsumerActiveForTest(false);
    pipeline::FrameOutcome idle;
    idle.renderFrame = cv::Mat(120, 480, CV_8UC3, cv::Scalar(10, 10, 10));
    pub.publish(std::move(idle));
    if (pub.storedFramesForTest() != 0) {
        std::cerr << "publisher: frame stored without active consumer, count="
                  << pub.storedFramesForTest() << std::endl;
        return false;
    }
    cv::Mat out;
    uint64_t seq = 0;
    if (pub.getRenderFrame(out, seq)) {
        std::cerr << "publisher: dropped frame must not be retrievable" << std::endl;
        return false;
    }

    pub.setPreviewConsumerActiveForTest(true);
    pipeline::FrameOutcome active;
    active.renderFrame = cv::Mat(120, 480, CV_8UC3, cv::Scalar(10, 10, 10));
    pipeline::DrawCommand rect;
    rect.kind = pipeline::DrawCommand::Kind::Rect;
    rect.rect = cv::Rect(100, 20, 100, 80);
    rect.bgrColor = {{0, 255, 0}};
    rect.thickness = 3;
    active.drawCommands.push_back(rect);
    pub.publish(std::move(active));
    if (pub.storedFramesForTest() != 1) {
        std::cerr << "publisher: active consumer must store frame, count="
                  << pub.storedFramesForTest() << std::endl;
        return false;
    }
    if (!pub.getRenderFrame(out, seq) || pub.drawApplicationsForTest() != 1) {
        std::cerr << "publisher: stored frame must be returned with draw applied once" << std::endl;
        return false;
    }
    if (pub.getRenderFrame(out, seq) || pub.drawApplicationsForTest() != 1) {
        std::cerr << "publisher: same seq must not reapply draw commands" << std::endl;
        return false;
    }
    return true;
}

// M3-3：默认时间窗判据——getRenderFrame 刷新活跃窗口；超过 maxIdleMs 后发布不再保存。
bool test_publisher_consumer_activity_window() {
    pipeline::ResultPublisher pub;
    long long clockMs = 1000;
    pub.setNowFnForTest([&] { return clockMs; });

    cv::Mat out;
    uint64_t seq = 0;
    pub.getRenderFrame(out, seq);  // 消费端首次轮询（尚无帧）：建立活跃窗口

    clockMs = 1200;  // 窗口内（≤500ms）
    pipeline::FrameOutcome first;
    first.renderFrame = cv::Mat(60, 80, CV_8UC3, cv::Scalar(5, 5, 5));
    pub.publish(std::move(first));
    if (pub.storedFramesForTest() != 1) {
        std::cerr << "publisher: publish within activity window must store, count="
                  << pub.storedFramesForTest() << std::endl;
        return false;
    }

    clockMs = 2000;  // 距上次消费 1000ms > 500ms：消费端视为不活跃
    pipeline::FrameOutcome stale;
    stale.renderFrame = cv::Mat(60, 80, CV_8UC3, cv::Scalar(5, 5, 5));
    pub.publish(std::move(stale));
    if (pub.storedFramesForTest() != 1) {
        std::cerr << "publisher: publish after idle window must be dropped, count="
                  << pub.storedFramesForTest() << std::endl;
        return false;
    }

    clockMs = 2100;  // 重新轮询后恢复存储
    pub.getRenderFrame(out, seq);
    clockMs = 2200;
    pipeline::FrameOutcome resumed;
    resumed.renderFrame = cv::Mat(60, 80, CV_8UC3, cv::Scalar(5, 5, 5));
    pub.publish(std::move(resumed));
    if (pub.storedFramesForTest() != 2) {
        std::cerr << "publisher: poll must re-arm activity window, count="
                  << pub.storedFramesForTest() << std::endl;
        return false;
    }
    return true;
}
