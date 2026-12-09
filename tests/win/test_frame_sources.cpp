// M4-1a：通用帧源拆分（IFrameSource / ICameraEnumerator）与图像序列、视频文件帧源的判别用例。
// 全部使用程序合成资产（临时目录图片 / 合成 MJPG AVI），不依赖任何物理摄像头或外部媒体文件。
#include "vf_service/FramePipeline.h"
#include "vf_service/ICameraEnumerator.h"
#include "vf_service/ImageSequenceSource.h"
#include "vf_service/RtspStreamSource.h"
#include "vf_service/VideoFileSource.h"
#include "vf_service/WinConfig.h"

#ifdef _WIN32
#include "vf_service/MfCamera.h"
#endif

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>

#include <gtest/gtest.h>
#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/videoio.hpp>

namespace {

// 临时目录：构造即清空重建，析构时递归删除；不向仓库根目录写任何文件。
class TempDir {
public:
    explicit TempDir(const std::string& tag) {
        static std::atomic<int> counter{0};
        path_ = std::filesystem::temp_directory_path() /
                ("rk3288_opencv_frame_sources_" + tag + "_" + std::to_string(++counter));
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
        std::filesystem::create_directories(path_, ec);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

bool writeImage(const std::filesystem::path& path, const cv::Scalar& bgr, int width = 8, int height = 6) {
    const cv::Mat image(height, width, CV_8UC3, bgr);
    return cv::imwrite(path.u8string(), image);
}

bool pixelIs(const cv::Mat& image, const cv::Scalar& expectedBgr) {
    if (image.empty() || image.type() != CV_8UC3) return false;
    const cv::Vec3b actual = image.at<cv::Vec3b>(0, 0);
    return actual[0] == static_cast<unsigned char>(expectedBgr[0]) &&
           actual[1] == static_cast<unsigned char>(expectedBgr[1]) &&
           actual[2] == static_cast<unsigned char>(expectedBgr[2]);
}

bool readOne(vf_service::IFrameSource& source, cv::Mat& frame, vf_service::FrameReadStatus& status) {
    std::uint64_t ts = 0;
    return source.readFrameBgr(frame, ts, status);
}

}  // namespace

// 1) ImageSequenceSource：按自然序（frame2 < frame10）读出全部帧；非循环模式末帧后返回 EndOfStream。
bool test_image_sequence_source_reads_natural_order() {
    TempDir temp("natural");
    const auto dir = temp.path();

    // 故意乱序写入，并混用 png/bmp 扩展名，覆盖排序与扩展名过滤两条路径。
    if (!writeImage(dir / "frame10.png", cv::Scalar(0, 0, 255))) return false;    // 红
    if (!writeImage(dir / "frame2.png", cv::Scalar(0, 255, 0))) return false;     // 绿
    if (!writeImage(dir / "frame1.bmp", cv::Scalar(255, 0, 0))) return false;     // 蓝
    // 非图片文件必须被忽略。
    { std::ofstream(dir / "notes.txt") << "not an image"; }

    vf_service::ImageSequenceSource source;
    vf_service::FrameSourceSpec spec;
    spec.type = vf_service::FrameSourceType::ImageSequence;
    spec.uri = dir.wstring();
    spec.loop = false;

    vf_service::SourceOpenResult open;
    if (!source.open(spec, open) || !open.ok) return false;

    cv::Mat frame;
    vf_service::FrameReadStatus status;
    if (!readOne(source, frame, status) || !pixelIs(frame, cv::Scalar(255, 0, 0))) return false;  // frame1
    if (!readOne(source, frame, status) || !pixelIs(frame, cv::Scalar(0, 255, 0))) return false;  // frame2
    if (!readOne(source, frame, status) || !pixelIs(frame, cv::Scalar(0, 0, 255))) return false;  // frame10

    if (readOne(source, frame, status)) return false;
    if (status.kind != vf_service::FrameReadStatusKind::EndOfStream) return false;
    if (status.code != "end_of_stream") return false;
    return true;
}

// 2) ImageSequenceSource：循环模式回到第 1 帧；不存在目录与空目录均受控失败而非崩溃。
bool test_image_sequence_source_loop_and_missing_dir() {
    TempDir temp("loop");
    const auto dir = temp.path();
    if (!writeImage(dir / "frame1.png", cv::Scalar(255, 0, 0))) return false;  // 蓝
    if (!writeImage(dir / "frame2.png", cv::Scalar(0, 255, 0))) return false;  // 绿

    vf_service::ImageSequenceSource source;
    vf_service::FrameSourceSpec spec;
    spec.type = vf_service::FrameSourceType::ImageSequence;
    spec.uri = dir.wstring();
    spec.loop = true;

    vf_service::SourceOpenResult open;
    if (!source.open(spec, open) || !open.ok) return false;

    cv::Mat frame;
    vf_service::FrameReadStatus status;
    if (!readOne(source, frame, status) || !pixelIs(frame, cv::Scalar(255, 0, 0))) return false;
    if (!readOne(source, frame, status) || !pixelIs(frame, cv::Scalar(0, 255, 0))) return false;
    if (!readOne(source, frame, status) || !pixelIs(frame, cv::Scalar(255, 0, 0))) return false;
    if (!readOne(source, frame, status) || !pixelIs(frame, cv::Scalar(0, 255, 0))) return false;

    // 不存在目录：受控失败，code 明确。
    vf_service::ImageSequenceSource missing;
    vf_service::FrameSourceSpec missingSpec = spec;
    missingSpec.uri = (temp.path() / "does_not_exist_subdir").wstring();
    vf_service::SourceOpenResult missingOpen;
    if (missing.open(missingSpec, missingOpen) || missingOpen.ok) return false;
    if (missingOpen.code != "dir_not_found") return false;
    if (missing.isOpen()) return false;
    missing.close();  // 未打开时 close 必须安全

    // 空目录：受控失败，code 明确。
    TempDir empty("empty");
    vf_service::ImageSequenceSource emptySource;
    vf_service::FrameSourceSpec emptySpec = spec;
    emptySpec.uri = empty.path().wstring();
    vf_service::SourceOpenResult emptyOpen;
    if (emptySource.open(emptySpec, emptyOpen) || emptyOpen.ok) return false;
    if (emptyOpen.code != "no_images") return false;
    return true;
}

// 3) VideoFileSource：打开合成 MJPG AVI，能读出指定帧数与宽高；非循环读到末尾返回 EndOfStream；
//    循环模式可回绕到首页继续读。
bool test_video_file_source_reads_synthetic_avi() {
    TempDir temp("video");
    const auto videoPath = temp.path() / "synthetic.avi";
    constexpr int kWidth = 32;
    constexpr int kHeight = 24;
    constexpr int kFrames = 5;

    {
        cv::VideoWriter writer;
        if (!writer.open(videoPath.u8string(), cv::VideoWriter::fourcc('M', 'J', 'P', 'G'), 25.0,
                         cv::Size(kWidth, kHeight))) {
            return false;
        }
        for (int i = 0; i < kFrames; ++i) {
            const cv::Mat frame(kHeight, kWidth, CV_8UC3,
                                cv::Scalar(10.0 * i, 20.0 * i, 30.0 * i));
            writer.write(frame);
        }
        writer.release();
    }

    // 显式 1000fps 节流：每帧间隔 1ms，避免测试按文件 25fps 拖慢。
    vf_service::FrameSourceSpec spec;
    spec.type = vf_service::FrameSourceType::VideoFile;
    spec.uri = videoPath.wstring();
    spec.fps = 1000;
    spec.loop = false;

    vf_service::VideoFileSource source;
    vf_service::SourceOpenResult open;
    if (!source.open(spec, open) || !open.ok) return false;

    int framesRead = 0;
    cv::Mat frame;
    vf_service::FrameReadStatus status;
    while (readOne(source, frame, status)) {
        if (frame.cols != kWidth || frame.rows != kHeight) return false;
        ++framesRead;
        if (framesRead > kFrames) return false;  // 非循环模式不得超读
    }
    if (framesRead != kFrames) return false;
    if (status.kind != vf_service::FrameReadStatusKind::EndOfStream) return false;

    // 循环模式：读 kFrames + 2 帧仍能继续（回绕到第 1 帧）。
    vf_service::FrameSourceSpec loopSpec = spec;
    loopSpec.loop = true;
    vf_service::VideoFileSource loopSource;
    if (!loopSource.open(loopSpec, open) || !open.ok) return false;
    for (int i = 0; i < kFrames + 2; ++i) {
        if (!readOne(loopSource, frame, status)) return false;
        if (frame.cols != kWidth || frame.rows != kHeight) return false;
    }
    return true;
}

// 4) VideoFileSource：缺失 / 损坏 / 空文件均返回明确错误码，不崩溃、不伪装成已打开。
bool test_video_file_source_rejects_invalid_input() {
    TempDir temp("video_invalid");

    vf_service::FrameSourceSpec spec;
    spec.type = vf_service::FrameSourceType::VideoFile;
    spec.uri = (temp.path() / "missing.avi").wstring();

    vf_service::VideoFileSource missing;
    vf_service::SourceOpenResult open;
    if (missing.open(spec, open) || open.ok) return false;
    if (open.code != "file_not_found") return false;

    const auto corruptPath = temp.path() / "corrupt.avi";
    { std::ofstream(corruptPath, std::ios::binary) << "this is not an avi file"; }
    vf_service::VideoFileSource corrupt;
    vf_service::FrameSourceSpec corruptSpec = spec;
    corruptSpec.uri = corruptPath.wstring();
    if (corrupt.open(corruptSpec, open) || open.ok) return false;
    if (open.code.empty()) return false;
    if (corrupt.isOpen()) return false;

    const auto emptyPath = temp.path() / "empty.avi";
    { std::ofstream(emptyPath, std::ios::binary); }
    vf_service::VideoFileSource empty;
    vf_service::FrameSourceSpec emptySpec = spec;
    emptySpec.uri = emptyPath.wstring();
    if (empty.open(emptySpec, open) || open.ok) return false;
    return true;
}

// 5) 抽象拆分判别（编译期）：物理相机实现同时满足 IFrameSource 与 ICameraEnumerator；
//    枚举器工厂在无摄像头机器上也必须返回可用对象（空列表合法）。
bool test_camera_interfaces_split() {
#ifdef _WIN32
    static_assert(std::is_base_of<vf_service::IFrameSource, vf_service::ICameraSource>::value,
                  "ICameraSource 必须是 IFrameSource 的兼容子接口");
    static_assert(std::is_base_of<vf_service::ICameraEnumerator, vf_service::MfCamera>::value,
                  "MfCamera 必须实现 ICameraEnumerator");
    static_assert(std::is_base_of<vf_service::IFrameSource, vf_service::MfCamera>::value,
                  "MfCamera 必须实现 IFrameSource");
#endif
    auto enumerator = vf_service::createCameraEnumerator();
    if (!enumerator) return false;
    const auto devices = enumerator->enumerateDevices();  // 无摄像头时为空，属合法结果
    (void)devices;
    return true;
}

// 6) 端到端：FramePipeline 注入 ImageSequenceSource（无任何物理摄像头）即可跑完处理循环并发布渲染帧。
bool test_pipeline_runs_with_image_sequence_source() {
    TempDir temp("pipeline");
    if (!writeImage(temp.path() / "frame1.png", cv::Scalar(255, 0, 0), 64, 48)) return false;
    if (!writeImage(temp.path() / "frame2.png", cv::Scalar(0, 255, 0), 64, 48)) return false;
    if (!writeImage(temp.path() / "frame3.png", cv::Scalar(0, 0, 255), 64, 48)) return false;

    vf_service::AppConfig cfg;
    cfg.model.recognition = "lbph";
    cfg.recognition.cascadePath = "assets/lbpcascade_frontalface.xml";
    cfg.recognition.databasePath = ".";
    cfg.dnn.enable = false;

    vf_service::FramePipeline pipeline;
    if (!pipeline.initialize(cfg)) return false;

    vf_service::FrameSourceSpec spec;
    spec.type = vf_service::FrameSourceType::ImageSequence;
    spec.uri = temp.path().wstring();
    spec.loop = true;

    pipeline.setCameraForTest(std::make_unique<vf_service::ImageSequenceSource>());
    pipeline.setFrameSourceSpecForTest(spec);
    if (!pipeline.startCameraByIndex(0, -1)) {
        pipeline.shutdown();
        return false;
    }

    bool gotFrame = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(5000);
    while (std::chrono::steady_clock::now() < deadline) {
        vf_service::RenderState state;
        if (pipeline.tryGetRenderState(state) && !state.bgr.empty()) {
            gotFrame = (state.bgr.cols == 64 && state.bgr.rows == 48);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    vf_service::FacesSnapshot snapshot;
    const bool gotSnapshot = pipeline.snapshotFaces(snapshot) &&
                             snapshot.frameWidth == 64 && snapshot.frameHeight == 48;

    pipeline.shutdown();
    return gotFrame && gotSnapshot;
}

namespace {

// M4-1b：可脚本化抓取器。共享 Script 记录跨重连实例的 open 时间与全局行为；
// 每个实例拥有独立的 closed 状态（close 只作用于当前实例，不影响下一轮重连）。
struct GrabberScript {
    std::mutex mu;
    bool deliverFirstFrame = false;
    bool failAlways = false;
    int openCount = 0;
    int grabCount = 0;
    std::vector<std::chrono::steady_clock::time_point> openTimes;
};

class ScriptedGrabber final : public vf_service::IRtspGrabber {
public:
    explicit ScriptedGrabber(std::shared_ptr<GrabberScript> script) : script_(std::move(script)) {}

    bool open(const std::string&, int, int, int, std::string& errOut) override {
        std::lock_guard<std::mutex> lock(script_->mu);
        if (closed_.load()) {
            errOut = "closed";
            return false;
        }
        ++script_->openCount;
        script_->openTimes.push_back(std::chrono::steady_clock::now());
        return true;
    }

    bool grab(cv::Mat& outBgr, std::string& errOut) override {
        bool fail = false;
        bool deliver = false;
        {
            std::lock_guard<std::mutex> lock(script_->mu);
            ++script_->grabCount;
            fail = script_->failAlways;
            deliver = script_->deliverFirstFrame;
            if (deliver) script_->deliverFirstFrame = false;
        }
        if (closed_.load()) {
            errOut = "closed";
            return false;
        }
        if (fail) {
            errOut = "stream_down";
            return false;
        }
        if (deliver) {
            outBgr = cv::Mat(16, 16, CV_8UC3, cv::Scalar(1, 2, 3));
            return true;
        }
        // 模拟后端阻塞读帧：只有本实例的 close() 才能解除。
        std::unique_lock<std::mutex> lock(mu_);
        cv_.wait(lock, [&] { return closed_.load(); });
        errOut = "closed";
        return false;
    }

    void close() override {
        closed_.store(true);
        cv_.notify_all();
    }

private:
    std::shared_ptr<GrabberScript> script_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::atomic<bool> closed_{false};
};

vf_service::RtspGrabberFactory scriptedFactory(std::shared_ptr<GrabberScript> script) {
    return [script] { return std::make_unique<ScriptedGrabber>(script); };
}

}  // namespace

// M4-1b：读帧后端阻塞时 readFrameBgr 仍按 readTimeoutMs 返回 Timeout，不拖住采集主循环；
// 含凭据的 URL 不出现在 info()；close() 能解除阻塞并回收线程（无死锁）。
TEST(FrameSourcesRtspTest, TimeoutDoesNotBlockAndCloseReclaimsThread) {
    auto script = std::make_shared<GrabberScript>();
    script->deliverFirstFrame = true;

    vf_service::RtspStreamSettings settings;
    settings.readTimeoutMs = 120;
    settings.reconnectMinMs = 60;
    settings.reconnectMaxMs = 1000;

    vf_service::RtspStreamSource source(settings, scriptedFactory(script));
    vf_service::FrameSourceSpec spec;
    spec.type = vf_service::FrameSourceType::RtspStream;
    spec.uri = L"rtsp://user:secret@example.invalid/live";
    vf_service::SourceOpenResult open;
    ASSERT_TRUE(source.open(spec, open));
    ASSERT_TRUE(open.ok);
    EXPECT_EQ(source.info().displayName.find(L"secret"), std::wstring::npos);

    cv::Mat frame;
    std::uint64_t ts = 0;
    vf_service::FrameReadStatus status;
    ASSERT_TRUE(source.readFrameBgr(frame, ts, status));

    // 第二次读取：worker 已阻塞在 grab 内，必须只在超时窗口内返回。
    const auto started = std::chrono::steady_clock::now();
    EXPECT_FALSE(source.readFrameBgr(frame, ts, status));
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - started).count();
    EXPECT_EQ(status.kind, vf_service::FrameReadStatusKind::Timeout);
    EXPECT_LT(elapsedMs, 1000);

    const auto closeStarted = std::chrono::steady_clock::now();
    source.close();
    const auto closeMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - closeStarted).count();
    EXPECT_LT(closeMs, 2000);
    EXPECT_FALSE(source.isOpen());
}

// M4-1b：连续断流时重连间隔按指数退避增长；恢复后能重新拿到帧。
TEST(FrameSourcesRtspTest, ReconnectUsesExponentialBackoffAndRecovers) {
    auto script = std::make_shared<GrabberScript>();
    script->failAlways = true;

    vf_service::RtspStreamSettings settings;
    settings.readTimeoutMs = 100;
    settings.reconnectMinMs = 40;
    settings.reconnectMaxMs = 2000;

    vf_service::RtspStreamSource source(settings, scriptedFactory(script));
    vf_service::FrameSourceSpec spec;
    spec.type = vf_service::FrameSourceType::RtspStream;
    spec.uri = L"rtsp://example.invalid/live";
    vf_service::SourceOpenResult open;
    ASSERT_TRUE(source.open(spec, open));

    // 等待至少 4 次 open（首次 + 3 次重连）。
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        {
            std::lock_guard<std::mutex> lock(script->mu);
            if (script->openCount >= 4) break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::vector<std::chrono::steady_clock::time_point> times;
    {
        std::lock_guard<std::mutex> lock(script->mu);
        ASSERT_GE(script->openCount, 4);
        times = script->openTimes;
    }
    const auto gap1 = std::chrono::duration_cast<std::chrono::milliseconds>(times[1] - times[0]).count();
    const auto gap2 = std::chrono::duration_cast<std::chrono::milliseconds>(times[2] - times[1]).count();
    const auto gap3 = std::chrono::duration_cast<std::chrono::milliseconds>(times[3] - times[2]).count();
    EXPECT_GE(gap1, 25);
    EXPECT_GE(gap2, static_cast<long long>(gap1 * 1.3));
    EXPECT_GE(gap3, static_cast<long long>(gap2 * 1.3));

    // 恢复：下一次打开后读到新帧。
    {
        std::lock_guard<std::mutex> lock(script->mu);
        script->failAlways = false;
        script->deliverFirstFrame = true;
    }
    bool recovered = false;
    cv::Mat frame;
    std::uint64_t ts = 0;
    vf_service::FrameReadStatus status;
    const auto recoverDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < recoverDeadline) {
        if (source.readFrameBgr(frame, ts, status)) {
            recovered = true;
            break;
        }
    }
    EXPECT_TRUE(recovered);
    source.close();
}

// M4-1b：非网络 scheme 受控拒绝，明确错误码。
TEST(FrameSourcesRtspTest, RejectsUnsupportedScheme) {
    vf_service::RtspStreamSource source;
    vf_service::FrameSourceSpec spec;
    spec.type = vf_service::FrameSourceType::RtspStream;
    spec.uri = L"file:///tmp/not-a-stream.mp4";
    vf_service::SourceOpenResult open;
    EXPECT_FALSE(source.open(spec, open));
    EXPECT_EQ(open.code, "unsupported_scheme");
    EXPECT_FALSE(source.isOpen());
}

// M4-1b：FramePipeline 从 AppConfig.source 直接装配图片序列源（生产配置路径，非测试接缝），
// 启动即跳过物理设备枚举并跑完处理循环。
TEST(FrameSourcesPipelineTest, InitializeImageSourceFromConfig) {
    TempDir temp("pipeline_config_source");
    ASSERT_TRUE(writeImage(temp.path() / "frame1.png", cv::Scalar(255, 0, 0), 48, 32));
    ASSERT_TRUE(writeImage(temp.path() / "frame2.png", cv::Scalar(0, 255, 0), 48, 32));

    vf_service::AppConfig cfg;
    cfg.model.recognition = "lbph";
    cfg.recognition.cascadePath = "assets/lbpcascade_frontalface.xml";
    cfg.recognition.databasePath = ".";
    cfg.dnn.enable = false;
    cfg.source.type = "images";
    cfg.source.uri = temp.path().wstring();
    cfg.source.loop = true;

    vf_service::FramePipeline pipeline;
    ASSERT_TRUE(pipeline.initialize(cfg));

    bool gotFrame = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        vf_service::RenderState state;
        if (pipeline.tryGetRenderState(state) && !state.bgr.empty()) {
            gotFrame = (state.bgr.cols == 48 && state.bgr.rows == 32);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    pipeline.shutdown();
    EXPECT_TRUE(gotFrame);
}

// M4-2a：运行时帧源热切换（图片序列目录 A → B），不重启处理线程；切回后渲染帧尺寸来自 B。
TEST(FrameSourcesPipelineTest, SwitchFrameSourceImagesAToBWithoutRestart) {
    TempDir temp("switch_source");
    const auto dirA = temp.path() / "a";
    const auto dirB = temp.path() / "b";
    std::error_code ec;
    std::filesystem::create_directories(dirA, ec);
    std::filesystem::create_directories(dirB, ec);
    ASSERT_TRUE(writeImage(dirA / "frame1.png", cv::Scalar(255, 0, 0), 48, 32));
    ASSERT_TRUE(writeImage(dirB / "frame1.png", cv::Scalar(0, 255, 0), 80, 60));

    vf_service::AppConfig cfg;
    cfg.model.recognition = "lbph";
    cfg.recognition.cascadePath = "assets/lbpcascade_frontalface.xml";
    cfg.recognition.databasePath = ".";
    cfg.dnn.enable = false;
    cfg.source.type = "images";
    cfg.source.uri = dirA.wstring();
    cfg.source.loop = true;

    vf_service::FramePipeline pipeline;
    ASSERT_TRUE(pipeline.initialize(cfg));

    const auto waitForSize = [&pipeline](int width, int height) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline) {
            vf_service::RenderState state;
            if (pipeline.tryGetRenderState(state) && !state.bgr.empty() &&
                state.bgr.cols == width && state.bgr.rows == height) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    };

    ASSERT_TRUE(waitForSize(48, 32));
    const std::uint64_t seqBefore = pipeline.currentFacesSeq();

    vf_service::SourceConfig next = cfg.source;
    next.uri = dirB.wstring();
    pipeline.switchFrameSource(next);

    EXPECT_TRUE(waitForSize(80, 60));
    EXPECT_TRUE(pipeline.runtimeReady());
    std::uint64_t advanced = 0;
    EXPECT_TRUE(pipeline.waitFacesSeqChanged(seqBefore, 5000, advanced));
    pipeline.shutdown();
}

// M4-2a：source 段任一字段变化都必须判为 ChangeKind::Source（先于 Camera/Preview）。
TEST(FrameSourcesPipelineTest, ClassifyChangeDetectsSourceFields) {
    vf_service::AppConfig a;
    vf_service::AppConfig b = a;

    b.source.type = "images";
    EXPECT_EQ(vf_service::classifyChange(a, b), vf_service::ChangeKind::Source);
    b = a;
    b.source.uri = L"rtsp://example.invalid/live";
    EXPECT_EQ(vf_service::classifyChange(a, b), vf_service::ChangeKind::Source);
    b = a;
    b.source.loop = true;
    EXPECT_EQ(vf_service::classifyChange(a, b), vf_service::ChangeKind::Source);
    b = a;
    b.source.readTimeoutMs += 1;
    EXPECT_EQ(vf_service::classifyChange(a, b), vf_service::ChangeKind::Source);
    b = a;
    b.source.reconnectMs += 1;
    EXPECT_EQ(vf_service::classifyChange(a, b), vf_service::ChangeKind::Source);

    b = a;
    b.camera.flipY = true;
    EXPECT_EQ(vf_service::classifyChange(a, b), vf_service::ChangeKind::Preview);
}
