// M4-1a：通用帧源拆分（IFrameSource / ICameraEnumerator）与图像序列、视频文件帧源的判别用例。
// 全部使用程序合成资产（临时目录图片 / 合成 MJPG AVI），不依赖任何物理摄像头或外部媒体文件。
#include "vf_service/FramePipeline.h"
#include "vf_service/ICameraEnumerator.h"
#include "vf_service/ImageSequenceSource.h"
#include "vf_service/VideoFileSource.h"
#include "vf_service/WinConfig.h"

#ifdef _WIN32
#include "vf_service/MfCamera.h"
#endif

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <type_traits>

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
