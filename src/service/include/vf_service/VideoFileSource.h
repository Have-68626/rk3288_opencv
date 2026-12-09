#pragma once


// 本地视频文件帧源（M4-1a）：经 OpenCV VideoCapture 读取 MP4 / AVI 等文件。
// 支持 loop 循环播放与按目标帧率的节流（spec.fps > 0 时以它为准，否则沿用文件自身帧率）。
// 非循环模式读到文件末尾返回 EndOfStream，而不是伪装成后端故障。

#include <memory>

#include "vf_service/IFrameSource.h"

namespace vf_service {

class VideoFileSource final : public IFrameSource {
public:
    VideoFileSource();
    ~VideoFileSource() override;

    VideoFileSource(const VideoFileSource&) = delete;
    VideoFileSource& operator=(const VideoFileSource&) = delete;

    bool open(const FrameSourceSpec& spec, SourceOpenResult& out) override;
    void close() override;
    bool readFrameBgr(cv::Mat& outBgr, std::uint64_t& outTs100ns, FrameReadStatus& status) override;
    bool isOpen() const override;
    SourceInfo info() const override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace vf_service
