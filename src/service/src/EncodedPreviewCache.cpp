#include "vf_service/EncodedPreviewCache.h"

#if VF_SERVICE_HAS_OPENCV
#include <opencv2/imgcodecs.hpp>
#endif

namespace vf_service {

EncodedPreviewCache::JpegPtr EncodedPreviewCache::getOrEncode(std::uint64_t seq, const cv::Mat& bgr,
                                                              int quality, std::size_t* encodeCountOut) {
#if VF_SERVICE_HAS_OPENCV
    if (bgr.empty()) {
        if (encodeCountOut) *encodeCountOut = encodeCount();
        return nullptr;
    }
    // 单飞：编码在锁内执行，保证同一 seq 的并发请求也只产生一次 imencode。编码耗时
    // 与帧尺寸相关（720p q80 约 10–20ms），期间阻塞的仅是其它预览消费者，不阻塞采集/推理。
    std::lock_guard<std::mutex> lock(mu_);
    if (jpeg_ && seq == seq_) {
        if (encodeCountOut) *encodeCountOut = encodeCount_;
        return jpeg_;
    }
    std::vector<unsigned char> buf;
    const std::vector<int> params = {cv::IMWRITE_JPEG_QUALITY, quality};
    if (!cv::imencode(".jpg", bgr, buf, params)) {
        if (encodeCountOut) *encodeCountOut = encodeCount_;
        return nullptr;
    }
    auto ptr = std::make_shared<const std::vector<unsigned char>>(std::move(buf));
    jpeg_ = ptr;
    seq_ = seq;
    ++encodeCount_;
    if (encodeCountOut) *encodeCountOut = encodeCount_;
    return ptr;
#else
    (void)seq;
    (void)bgr;
    (void)quality;
    if (encodeCountOut) *encodeCountOut = 0;
    return nullptr;
#endif
}

}  // namespace vf_service
