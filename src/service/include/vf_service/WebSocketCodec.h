#pragma once

// 轻量 RFC 6455 WebSocket 帧编解码（A1-3）。
// 仅覆盖服务端所需子集：握手 Accept-Key、文本/二进制/控制帧编解码、客户端掩码、
// 126/127 扩展长度与 1 MiB 单帧硬上限（越界返回协议错误）。

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace vf_service {

enum class WsOpcode : std::uint8_t {
    Continuation = 0x0,
    Text = 0x1,
    Binary = 0x2,
    Close = 0x8,
    Ping = 0x9,
    Pong = 0xA,
};

struct WsFrame {
    bool fin = true;
    WsOpcode opcode = WsOpcode::Text;
    bool masked = false;
    std::string payload;
};

enum class WsDecodeStatus {
    NeedMore,
    Ok,
    ProtocolError,
};

inline constexpr std::size_t kMaxWsFramePayload = 1024 * 1024;  // 1 MiB 硬上限

class WebSocketCodec {
public:
    // base64(SHA1(clientKey || "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"))；失败返回空串。
    static std::string computeAcceptKey(std::string_view clientKey);

    // mask=true 时生成随机 4 字节掩码并逐字节异或负载；失败返回空。
    static std::vector<std::uint8_t> encodeFrame(WsOpcode opcode, std::string_view payload, bool mask);

    // 解析缓冲区首帧：Ok 时填充 frameOut/consumedOut；NeedMore 表示数据不足；
    // ProtocolError 覆盖 RSV 置位、未知 opcode、非最小长度编码、控制帧违规与超 1 MiB。
    static WsDecodeStatus tryDecodeFrame(std::string_view buffer, WsFrame& frameOut, std::size_t& consumedOut,
                                         std::string* errOut = nullptr);
};

}  // namespace vf_service
