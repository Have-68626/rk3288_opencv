// Task W2-3（W-04）：ServiceGuardClient 实现（Windows 真实回环 HTTP 客户端；其它平台空桩）。
//
// 关键约定（与控制器裁决一致）：
//  - 配置 fail-closed：只接受精确回环 host（127.0.0.1 / localhost）、非 0 端口、16..256 的
//    可见 ASCII token；不满足则保持未配置，绝不把 token 发往远端。
//  - Windows 实现用 Winsock + 本地 SocketGuard/WsaGuard RAII（scripts/testing/raii.py 只认
//    名为 SocketGuard 的包装作用域）；本文件不链接任何额外的 WinHTTP 库。
//  - 连接、发送、接收都受同一个整体截止时间约束，拒绝连接/超时快速返回，绝不挂起。
//  - token 仅放入请求头，绝不进入错误码、日志或返回值。

#include "vf_service/ServiceGuardClient.h"

#include <algorithm>
#include <chrono>
#include <string>
#include <utility>

#ifdef _WIN32
#include "vf_service/PlatformNet.h"
#endif

namespace vf_service {
namespace {

#ifdef _WIN32
std::string trimAscii(std::string s) {
    auto isWs = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!s.empty() && isWs(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && isWs(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

namespace net = vf_service::net;

// RAII 包装 net::Socket：析构自动关闭。本类是 raii.py 识别的唯一 socket 作用域，
// 裸 socket() 只允许出现在这里的静态工厂体内。
struct SocketGuard {
    net::Socket s = net::kInvalidSocket;

    SocketGuard() = default;
    explicit SocketGuard(net::Socket s_) : s(s_) {}
    ~SocketGuard() {
        if (s != net::kInvalidSocket) net::closeSocket(s);
    }
    SocketGuard(const SocketGuard&) = delete;
    SocketGuard& operator=(const SocketGuard&) = delete;
    explicit operator bool() const { return s != net::kInvalidSocket; }

    static SocketGuard createTcp(int family) {
        return SocketGuard(socket(family, SOCK_STREAM, IPPROTO_TCP));
    }
};

// Winsock 运行时 RAII：WSAStartup/WsaCleanup 成对引用计数；声明顺序保证 socket 先析构。
struct WsaGuard {
    bool ok = false;
    WsaGuard() { ok = net::ensureRuntime(); }
    ~WsaGuard() {
        if (ok) net::shutdownRuntime();
    }
    WsaGuard(const WsaGuard&) = delete;
    WsaGuard& operator=(const WsaGuard&) = delete;
};

int remainingMs(std::chrono::steady_clock::time_point deadline) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                          deadline - std::chrono::steady_clock::now())
                          .count();
    if (left <= 0) return 0;
    return static_cast<int>(std::min<long long>(left, 0x7fffffffLL));
}

void setSocketTimeouts(net::Socket s, int timeoutMs) {
    const DWORD tv = static_cast<DWORD>(std::max(1, timeoutMs));
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
}

// 非阻塞 connect + select 限时等待，保证不可达/被丢弃的回环连接也不会突破 timeoutMs。
bool connectWithDeadline(net::Socket s, const sockaddr_in& addr,
                         std::chrono::steady_clock::time_point deadline, int& errOut) {
    u_long nonBlocking = 1;
    if (ioctlsocket(s, FIONBIO, &nonBlocking) != 0) {
        errOut = net::lastError();
        return false;
    }
    const int rc = connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
    if (rc != 0) {
        const int err = net::lastError();
        if (err != WSAEWOULDBLOCK && err != WSAEINPROGRESS) {
            errOut = err;
            return false;
        }
        for (;;) {
            const int remain = remainingMs(deadline);
            if (remain <= 0) {
                errOut = WSAETIMEDOUT;
                return false;
            }
            fd_set writeSet;
            FD_ZERO(&writeSet);
            FD_SET(s, &writeSet);
            fd_set exceptSet;
            FD_ZERO(&exceptSet);
            FD_SET(s, &exceptSet);
            timeval tv{};
            tv.tv_sec = remain / 1000;
            tv.tv_usec = (remain % 1000) * 1000;
            const int ready = select(0, nullptr, &writeSet, &exceptSet, &tv);
            if (ready < 0) {
                const int e = net::lastError();
                if (e == WSAEINTR) continue;
                errOut = e;
                return false;
            }
            if (ready == 0) {
                errOut = WSAETIMEDOUT;
                return false;
            }
            int soErr = 0;
            int optLen = static_cast<int>(sizeof(soErr));
            getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soErr), &optLen);
            if (soErr != 0) {
                errOut = soErr;
                return false;
            }
            break;
        }
    }
    // 恢复阻塞模式；后续 send/recv 由 SO_SNDTIMEO/SO_RCVTIMEO 与整体截止时间共同约束。
    u_long blocking = 0;
    ioctlsocket(s, FIONBIO, &blocking);
    return true;
}

bool parseStatusCode(const std::string& statusLine, int& codeOut) {
    // 期望 "HTTP/1.x NNN ..."；拒绝非 HTTP/1.x 与不足三位数字的状态行。
    if (statusLine.rfind("HTTP/1.", 0) != 0) return false;
    const std::size_t sp = statusLine.find(' ');
    if (sp == std::string::npos) return false;
    std::size_t pos = sp;
    while (pos < statusLine.size() && statusLine[pos] == ' ') ++pos;
    if (pos + 3 > statusLine.size()) return false;
    int code = 0;
    for (std::size_t i = 0; i < 3; ++i) {
        const char c = statusLine[pos + i];
        if (c < '0' || c > '9') return false;
        code = code * 10 + (c - '0');
    }
    if (pos + 3 < statusLine.size() && statusLine[pos + 3] != ' ') return false;
    codeOut = code;
    return true;
}

// 在响应头块内查找 Content-Length（大小写不敏感）；返回 false 表示未提供。
bool headerContentLength(const std::string& headers, std::size_t& lenOut) {
    std::string lower = headers;
    for (auto& c : lower) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    const std::string key = "\r\ncontent-length:";
    std::size_t pos = lower.find(key);
    if (pos == std::string::npos) {
        if (lower.rfind("content-length:", 0) == 0) {
            pos = 0;
        } else {
            return false;
        }
    } else {
        pos += key.size();
    }
    while (pos < lower.size() && (lower[pos] == ' ' || lower[pos] == '\t')) ++pos;
    if (pos >= lower.size() || lower[pos] < '0' || lower[pos] > '9') return false;
    std::size_t value = 0;
    while (pos < lower.size() && lower[pos] >= '0' && lower[pos] <= '9') {
        if (value > (static_cast<std::size_t>(-1) - 9) / 10) return false;
        value = value * 10 + static_cast<std::size_t>(lower[pos] - '0');
        ++pos;
    }
    lenOut = value;
    return true;
}
#endif  // _WIN32

}  // namespace

ServiceGuardClient::ServiceGuardClient() = default;

ServiceGuardClient::ServiceGuardClient(Config cfg) { configure(std::move(cfg)); }

void ServiceGuardClient::configure(Config cfg) {
    // 先清空为 fail-closed 状态：任何校验失败或异常都回到未配置，不保留旧配置的 token。
    cfg_ = Config{};
    configured_ = false;
#ifdef _WIN32
    try {
        if (!platformSupported()) return;
        const std::string host = trimAscii(std::move(cfg.host));
        const std::string token = trimAscii(std::move(cfg.token));
        if (host != "127.0.0.1" && host != "localhost") return;
        if (cfg.port == 0) return;
        // token 长度下限 16 防止弱口令误用；上限 256 防止异常膨胀；仅可见 ASCII 防止请求头注入。
        if (token.size() < 16 || token.size() > 256) return;
        for (const char ch : token) {
            const unsigned char c = static_cast<unsigned char>(ch);
            if (c < 0x21 || c > 0x7e) return;
        }
        // 默认 7000ms 对齐守护 engineStopTimeoutMs=5000ms（+2s 余量），避免慢 stop/restart 误报 503；
        // 上限 30000ms 防止异常配置长期占用请求线程。
        int timeoutMs = cfg.timeoutMs <= 0 ? 7000 : cfg.timeoutMs;
        if (timeoutMs > 30000) timeoutMs = 30000;

        cfg_.host = host;
        cfg_.port = cfg.port;
        cfg_.token = token;
        cfg_.timeoutMs = timeoutMs;
        configured_ = true;
    } catch (...) {
        // 兑现「绝不抛异常」契约：异常时回落未配置。
        cfg_ = Config{};
        configured_ = false;
    }
#else
    (void)cfg;
#endif
}

bool ServiceGuardClient::isConfigured() const { return configured_ && platformSupported(); }

ServiceGuardClient::Response ServiceGuardClient::request(const std::string& method, const std::string& path) {
    Response out;
    out.errorCode = "service_guard_unavailable";
#ifndef _WIN32
    // 非 Windows 空桩：不 include/链接任何 Win32/WinHTTP 符号，恒不可用。
    (void)method;
    (void)path;
    return out;
#else
    try {
        if (!isConfigured()) return out;
        if ((method != "GET" && method != "POST") || path.empty() || path.front() != '/' ||
            path.find('\r') != std::string::npos || path.find('\n') != std::string::npos ||
            path.find(' ') != std::string::npos) {
            out.errorCode = "invalid_request";
            return out;
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(cfg_.timeoutMs);
        WsaGuard wsa;
        if (!wsa.ok) {
            out.errorCode = "connect_failed";
            return out;
        }
        SocketGuard sock = SocketGuard::createTcp(AF_INET);
        if (!sock) {
            out.errorCode = "connect_failed";
            return out;
        }
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(cfg_.port);
        // 配置校验已限定 host 为精确回环字面量；连接统一落到 IPv4 回环，避免 DNS 解析歧义。
        if (inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) != 1) {
            out.errorCode = "connect_failed";
            return out;
        }
        int connErr = 0;
        if (!connectWithDeadline(sock.s, addr, deadline, connErr)) {
            out.errorCode = (connErr == WSAETIMEDOUT) ? "timeout" : "connect_failed";
            return out;
        }

        // 请求头：不发送 Origin/Sec-Fetch-Site（W2-2 服务端对无来源头的服务端客户端放行），
        // 写操作仍由回环 Host 头通过来源校验。
        std::string req;
        req.reserve(256);
        req += method + " " + path + " HTTP/1.1\r\n";
        req += "Host: " + cfg_.host + ":" + std::to_string(cfg_.port) + "\r\n";
        req += "X-VF-Guard-Token: " + cfg_.token + "\r\n";
        req += "Connection: close\r\n";
        if (method == "POST") req += "Content-Length: 0\r\n";
        req += "\r\n";

        std::size_t sent = 0;
        while (sent < req.size()) {
            const int remain = remainingMs(deadline);
            if (remain <= 0) {
                out.errorCode = "timeout";
                return out;
            }
            setSocketTimeouts(sock.s, remain);
            const std::ptrdiff_t w = net::sendSome(sock.s, req.data() + sent, req.size() - sent);
            if (w <= 0) {
                out.errorCode = (net::lastError() == WSAETIMEDOUT) ? "timeout" : "connect_failed";
                return out;
            }
            sent += static_cast<std::size_t>(w);
        }

        // 读取完整响应（Connection: close，读至 EOF；受整体截止时间与上限约束）。
        constexpr std::size_t kMaxResponseBytes = 256 * 1024;
        std::string raw;
        char buf[4096];
        for (;;) {
            const int remain = remainingMs(deadline);
            if (remain <= 0) {
                out.errorCode = "timeout";
                return out;
            }
            setSocketTimeouts(sock.s, remain);
            const int n = recv(sock.s, buf, static_cast<int>(sizeof(buf)), 0);
            if (n == 0) break;
            if (n < 0) {
                const int e = net::lastError();
                if (e == WSAEINTR) continue;
                out.errorCode = (e == WSAETIMEDOUT || e == WSAEWOULDBLOCK) ? "timeout" : "connect_failed";
                return out;
            }
            raw.append(buf, static_cast<std::size_t>(n));
            if (raw.size() > kMaxResponseBytes) {
                out.errorCode = "invalid_response";
                return out;
            }
            // 若头块已完整且含合法 Content-Length，读满声明的 body 即停，不依赖对端关闭连接；
            // 避免未来 keep-alive/多余字节拖到截止时间而误报 503。无 Content-Length 才读至 EOF。
            const std::size_t hend = raw.find("\r\n\r\n");
            if (hend != std::string::npos) {
                std::size_t declared = 0;
                if (headerContentLength(raw.substr(0, hend), declared) &&
                    raw.size() - (hend + 4) >= declared) {
                    break;
                }
            }
        }
        const std::size_t lineEnd = raw.find("\r\n");
        const std::string statusLine = lineEnd == std::string::npos ? raw : raw.substr(0, lineEnd);
        int status = 0;
        if (!parseStatusCode(statusLine, status)) {
            out.errorCode = "invalid_response";
            return out;
        }
        const std::size_t headerEnd = raw.find("\r\n\r\n");
        if (headerEnd == std::string::npos) {
            out.errorCode = "invalid_response";
            return out;
        }
        const std::string headers = raw.substr(0, headerEnd);
        std::string body = raw.substr(headerEnd + 4);
        std::size_t contentLength = 0;
        if (headerContentLength(headers, contentLength) && body.size() > contentLength) {
            body.resize(contentLength);
        }
        out.reachable = true;
        out.httpStatus = status;
        out.body = std::move(body);
        out.available = (status == 200);
        out.errorCode = out.available ? std::string() : std::string("http_error");
        return out;
    } catch (...) {
        // 契约要求绝不抛异常：任何意外（含内存分配失败）都折回不可用。
        Response fallback;
        fallback.errorCode = "service_guard_unavailable";
        return fallback;
    }
#endif
}

ServiceGuardClient::Response ServiceGuardClient::getStatus() {
    return request("GET", "/api/guard/status");
}

ServiceGuardClient::Response ServiceGuardClient::postEngineAction(const std::string& action) {
    if (action != "start" && action != "stop" && action != "restart") {
        Response r;
        r.errorCode = "invalid_action";
        return r;
    }
    try {
        return request("POST", "/api/guard/engine/" + action);
    } catch (...) {
        Response r;
        r.errorCode = "service_guard_unavailable";
        return r;
    }
}

bool ServiceGuardClient::platformSupported() {
#ifdef _WIN32
    return true;
#else
    return false;
#endif
}

}  // namespace vf_service
