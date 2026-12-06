#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

namespace pipeline {

// M1-2（契约 #2）：与像素无关的绘制命令。核心路径只产出命令列表，
// 像素合成统一由渲染边界（ResultPublisher::getRenderFrame / JNI 预览）应用。
struct DrawCommand {
    enum class Kind { Rect, Text };

    Kind kind = Kind::Rect;
    cv::Rect rect;                       // Kind::Rect 使用
    cv::Point origin;                    // Kind::Text 使用
    std::string text;                    // Kind::Text 使用
    std::array<std::uint8_t, 3> bgrColor{{0, 0, 0}};
    int thickness = 1;
    double fontScale = 0.6;              // 仅 Kind::Text 使用
};

// 按顺序把命令就地应用到调用方提供的帧上（唯一允许调用 rectangle/putText 的边界）。
inline void applyDrawCommands(cv::Mat& frame, const std::vector<DrawCommand>& commands) {
    for (const auto& cmd : commands) {
        const cv::Scalar color(cmd.bgrColor[0], cmd.bgrColor[1], cmd.bgrColor[2]);
        if (cmd.kind == DrawCommand::Kind::Rect) {
            cv::rectangle(frame, cmd.rect, color, cmd.thickness);
        } else {
            cv::putText(frame, cmd.text, cmd.origin, cv::FONT_HERSHEY_SIMPLEX,
                        cmd.fontScale, color, cmd.thickness);
        }
    }
}

}  // namespace pipeline
