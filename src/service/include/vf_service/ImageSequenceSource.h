#pragma once


// 目录图片序列帧源（M4-1a）：按自然序读取目录内 PNG / JPG / JPEG / BMP。
// 用途：无物理摄像头环境下的确定性端到端回归与离线验证（服务层与 vf_cli 可选消费）。
// 支持非循环（末帧后返回 EndOfStream）与循环两种播放模式。

#include <cstddef>
#include <filesystem>
#include <vector>

#include "vf_service/IFrameSource.h"

namespace vf_service {

class ImageSequenceSource final : public IFrameSource {
public:
    ImageSequenceSource() = default;
    explicit ImageSequenceSource(std::filesystem::path directory);
    ~ImageSequenceSource() override = default;

    ImageSequenceSource(const ImageSequenceSource&) = delete;
    ImageSequenceSource& operator=(const ImageSequenceSource&) = delete;

    // spec.uri 非空时覆盖构造目录；loop 决定末帧后回到第 1 帧还是返回 EndOfStream。
    bool open(const FrameSourceSpec& spec, SourceOpenResult& out) override;
    void close() override;
    bool readFrameBgr(cv::Mat& outBgr, std::uint64_t& outTs100ns, FrameReadStatus& status) override;
    bool isOpen() const override { return open_; }
    SourceInfo info() const override;

private:
    std::filesystem::path dir_;
    std::vector<std::filesystem::path> files_;
    std::size_t next_ = 0;
    bool loop_ = false;
    bool open_ = false;
    bool endOfStream_ = false;
    int declaredFps_ = 0;
    int lastWidth_ = 0;
    int lastHeight_ = 0;
};

}  // namespace vf_service
