#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

// 服务层对 OpenCV 的可选依赖（与 StreamSessionRunner.h 同口径）：无 OpenCV 时提供
// 最小 Mat 占位，类仍可编译/链接，getOrEncode 恒返回 nullptr。
#ifndef VF_SERVICE_HAS_OPENCV
#if defined(__has_include)
#if __has_include(<opencv2/core.hpp>)
#define VF_SERVICE_HAS_OPENCV 1
#else
#define VF_SERVICE_HAS_OPENCV 0
#endif
#else
#define VF_SERVICE_HAS_OPENCV 0
#endif
#endif

#if VF_SERVICE_HAS_OPENCV
#include <opencv2/core.hpp>
#else
namespace cv {
struct Mat {
    int rows = 0;
    int cols = 0;
    void* data = nullptr;
};
}  // namespace cv
#endif

namespace vf_service {

// M3-2：帧级共享 JPEG 编码缓存。
// 以单调递增的 frameSeq 为键：同一帧的所有预览消费者（HTTP /api/v1/preview.jpg 与多路
// MJPEG 会话）共享同一份只读 JPEG 字节，每帧至多编码一次；无人请求时不编码（懒编码）。
// 线程安全：编码在互斥锁内完成（单飞），并发同 seq 请求也只产生一次 imencode。
// 锁序：本锁只覆盖 JPEG 编码，不参与 FramePipeline 的 renderMu_/facesSeq 锁序；
// 调用方 getPreviewJpeg 先在 renderMu_ 下浅拷贝 Mat 头再释放锁，避免锁嵌套。
class EncodedPreviewCache {
public:
    using JpegPtr = std::shared_ptr<const std::vector<unsigned char>>;

    // 同一 seq 命中返回同一只读缓冲；否则编码一次。bgr 为空或编码失败返回 nullptr
    // （不推进缓存、不计入编码次数）。encodeCountOut 回填累计编码次数（可为空）。
    JpegPtr getOrEncode(std::uint64_t seq, const cv::Mat& bgr, int quality = 80,
                        std::size_t* encodeCountOut = nullptr);

    std::size_t encodeCount() const {
        std::lock_guard<std::mutex> lock(mu_);
        return encodeCount_;
    }

private:
    mutable std::mutex mu_;
    std::uint64_t seq_ = 0;
    JpegPtr jpeg_;
    std::size_t encodeCount_ = 0;
};

}  // namespace vf_service
