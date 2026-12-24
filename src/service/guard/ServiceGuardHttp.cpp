// Task W2-2（W-04）：vf_service_guard 的回环控制 HTTP 面与安全内嵌管理页实现。
//
// 关键约定（与控制器裁决一致）：
//  - 仅回环绑定：isAllowedLoopbackBindHost 只接受 "127.0.0.1"/"localhost"，start() 在建 socket
//    之前校验，失败时不留半初始化句柄或监听。
//  - 所有 socket 经本地 SocketGuard RAII 管理（scripts/testing/raii.py 只认这个类名）；
//    本文件其余位置不出现裸 socket/closesocket/closeSocket。
//  - 单线程 accept 顺序处理请求：start/stop/restart 天然串行，长阻塞的 stopEngine 不会持锁
//    卡死 status；每个连接独立 SocketGuard，超时收口防慢客户端挂死。
//  - 认证双通道同权：`X-VF-Guard-Token`（磁盘持久 token）或内存短期会话 Cookie；
//    两者都走恒定时间比较。内存会话由 BCryptGenRandom 生成，与持久 token 无关，
//    绝不写入 HTML/JS/日志/错误串；控制台只打印一次性回环会话链接。
//  - 写操作校验 Host / Sec-Fetch-Site / Origin：只拒绝 cross-site 与非回环来源，
//    缺失来源头（curl/服务端客户端）放行以兼容 W2-3 ServiceGuardClient。
//  - 日志输出前再做一次防御性脱敏，tail 夹到 1..1000。

#include "ServiceGuardHttp.h"

#include "ServiceGuardCore.h"
#include "vf_service/PlatformNet.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#endif

namespace vf_service::guard {

namespace {

constexpr std::size_t kMaxHeaderBytes = 16 * 1024;
constexpr std::size_t kMaxBodyBytes = 64 * 1024;
constexpr int kSocketTimeoutMs = 4000;
constexpr int kRequestDeadlineMs = 5000;  // 自收到首字节起的整体绝对截止时间（防慢滴占住单线程循环）
constexpr int kAcceptBacklog = 8;
constexpr int kAcceptRetryMs = 20;
constexpr std::size_t kMaxLogTailLines = 1000;
constexpr std::size_t kDefaultLogTailLines = 100;
constexpr std::size_t kSessionTokenBytes = 32;  // 32 字节随机 → 64 位 hex

std::string toLowerAscii(std::string s) {
    for (auto& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::string trimAscii(std::string s) {
    auto isWs = [](unsigned char c) { return std::isspace(c) != 0; };
    while (!s.empty() && isWs(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && isWs(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

// 恒定时间比较：长度不同直接不等（长度本身不敏感）；同长逐字节 XOR 归并后一次判定，
// 防止通过首个差异字节的提前返回推断凭据前缀。
bool constantTimeEquals(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);
    }
    return diff == 0;
}

std::string jsonEscape(const std::string& in) {
    // 说明：日志按 UTF-8 字节透传，这里只转义 JSON 必需字符（引号/反斜杠/控制字符）；
    // 非法 UTF-8 字节不做有损替换，交由前端解码端处理，避免改动日志原文。
    std::string out;
    out.reserve(in.size() + 8);
    for (const char ch : in) {
        const unsigned char c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[7];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(ch);
                }
                break;
        }
    }
    return out;
}

// 防御性脱敏：核心日志线程已脱敏，这里再兜一层，防止日志文件被篡改后经 API 泄漏持久 token。
std::string redactSecret(const std::string& line, const std::string& secret) {
    if (secret.empty()) return line;
    std::string out = line;
    std::size_t pos = 0;
    while ((pos = out.find(secret, pos)) != std::string::npos) {
        out.replace(pos, secret.size(), "[REDACTED]");
        pos += 10;  // strlen("[REDACTED]")
    }
    return out;
}

std::string statusText(int code) {
    switch (code) {
        case 200: return "OK";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 408: return "Request Timeout";
        case 413: return "Payload Too Large";
        case 500: return "Internal Server Error";
        default: return "OK";
    }
}

bool fillRandomBytes(unsigned char* out, std::size_t n) {
#ifdef _WIN32
    return BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(out), static_cast<ULONG>(n),
                           BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#else
    (void)out;
    (void)n;
    return false;
#endif
}

std::string randomHexToken(std::size_t bytes) {
    std::vector<unsigned char> raw(bytes, 0);
    if (!fillRandomBytes(raw.data(), raw.size())) return {};
    static const char* kHex = "0123456789abcdef";
    std::string out;
    out.reserve(bytes * 2);
    for (const unsigned char b : raw) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

// 管理页静态 HTML：不嵌入任何持久凭据或会话凭据，JS 只用同源 Cookie 调控制 API。
// CSP 见响应头（frame-ancestors 'none' 强制存在）；页面样式与脚本内联，故显式允许并禁止其余来源。
const char* const kAdminPageHtml = R"HTML(<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<title>vf_service_guard 控制台</title>
<style>
body { font-family: system-ui, sans-serif; margin: 24px; color: #1f2933; }
h1 { font-size: 18px; }
pre { background: #f3f4f6; padding: 12px; border-radius: 6px; overflow: auto; max-height: 220px; }
button { margin-right: 8px; padding: 6px 12px; }
</style>
</head>
<body>
<h1>vf_service_guard 控制台</h1>
<p>仅本机回环会话可访问；本页面不包含任何磁盘持久凭据。</p>
<pre id="status">加载中...</pre>
<div>
<button id="btn-start" type="button">启动引擎</button>
<button id="btn-stop" type="button">停止引擎</button>
<button id="btn-restart" type="button">重启引擎</button>
</div>
<pre id="logs"></pre>
<script>
async function refresh() {
  try {
    const s = await fetch('/api/guard/status', { credentials: 'same-origin', cache: 'no-store' });
    document.getElementById('status').textContent = await s.text();
    const l = await fetch('/api/guard/logs?tail=50', { credentials: 'same-origin', cache: 'no-store' });
    document.getElementById('logs').textContent = await l.text();
  } catch (e) {
    document.getElementById('status').textContent = '请求失败';
  }
}
async function act(path) {
  try {
    await fetch(path, { method: 'POST', credentials: 'same-origin' });
  } finally {
    await refresh();
  }
}
document.getElementById('btn-start').onclick = function () { act('/api/guard/engine/start'); };
document.getElementById('btn-stop').onclick = function () { act('/api/guard/engine/stop'); };
document.getElementById('btn-restart').onclick = function () { act('/api/guard/engine/restart'); };
refresh();
</script>
</body>
</html>
)HTML";

struct HttpRequest {
    std::string method;
    std::string path;
    std::string query;
    std::vector<std::pair<std::string, std::string>> headers;  // 名小写、值已 trim
    std::string body;

    bool header(const std::string& lowerName, std::string& out) const {
        for (const auto& h : headers) {
            if (h.first == lowerName) {
                out = h.second;
                return true;
            }
        }
        return false;
    }
};

struct HttpResponse {
    int status = 200;
    std::string contentType = "application/json; charset=utf-8";
    std::vector<std::pair<std::string, std::string>> extraHeaders;
    std::string body;
};

std::string buildRawResponse(const HttpResponse& resp) {
    std::string out;
    out.reserve(resp.body.size() + 512);
    out += "HTTP/1.1 " + std::to_string(resp.status) + " " + statusText(resp.status) + "\r\n";
    out += "Content-Type: " + resp.contentType + "\r\n";
    out += "Cache-Control: no-store\r\n";
    out += "X-Content-Type-Options: nosniff\r\n";
    out += "Content-Length: " + std::to_string(resp.body.size()) + "\r\n";
    out += "Connection: close\r\n";
    for (const auto& h : resp.extraHeaders) {
        out += h.first + ": " + h.second + "\r\n";
    }
    out += "\r\n";
    out += resp.body;
    return out;
}

HttpResponse jsonResponse(int status, const std::string& body) {
    HttpResponse resp;
    resp.status = status;
    resp.body = body;
    return resp;
}

HttpResponse jsonError(int status, const std::string& code) {
    return jsonResponse(status, "{\"ok\":false,\"error\":\"" + code + "\"}");
}

// 提取 query 参数：区分「缺省」与「存在但为空」，避免 ?session= 被当作有效。
bool queryParam(const std::string& query, const std::string& key, std::string& out) {
    std::size_t pos = 0;
    while (pos <= query.size()) {
        const std::size_t amp = query.find('&', pos);
        const std::string part = query.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
        const std::size_t eq = part.find('=');
        const std::string k = eq == std::string::npos ? part : part.substr(0, eq);
        if (k == key) {
            out = eq == std::string::npos ? std::string() : part.substr(eq + 1);
            return true;
        }
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return false;
}

// 从 Cookie 头提取指定 Cookie 值（仅处理服务端自设的 vf_guard_session）。
std::string cookieValue(const std::string& cookieHeader, const std::string& name) {
    std::size_t pos = 0;
    while (pos < cookieHeader.size()) {
        const std::size_t semi = cookieHeader.find(';', pos);
        const std::string part =
            trimAscii(cookieHeader.substr(pos, semi == std::string::npos ? std::string::npos : semi - pos));
        const std::size_t eq = part.find('=');
        if (eq != std::string::npos && trimAscii(part.substr(0, eq)) == name) {
            return trimAscii(part.substr(eq + 1));
        }
        if (semi == std::string::npos) break;
        pos = semi + 1;
    }
    return {};
}

std::string statusJson(const GuardSnapshot& s, std::uint16_t boundPort) {
    std::string out = "{\"ok\":true";
    out += ",\"pid\":" + std::to_string(s.pid);
    out += ",\"port\":" + std::to_string(s.port);
    out += ",\"version\":\"" + jsonEscape(s.version) + "\"";
    out += ",\"uptime_ms\":" + std::to_string(s.uptimeMs);
    out += ",\"last_exit_reason\":\"" + jsonEscape(s.lastExitReason) + "\"";
    out += ",\"health\":\"" + jsonEscape(s.health) + "\"";
    out += ",\"restart_count\":" + std::to_string(s.restartCount);
    out += ",\"next_restart_delay_ms\":" + std::to_string(s.nextRestartDelayMs);
    out += ",\"bound_port\":" + std::to_string(boundPort);
    out += "}";
    return out;
}

}  // namespace

bool isAllowedLoopbackBindHost(const std::string& host) {
    // 只认精确回环字面量：不做 DNS 解析、不接受通配地址或任意网卡地址，避免绑定面被扩大。
    return host == "127.0.0.1" || host == "localhost";
}

#ifdef _WIN32

namespace {

// RAII 包装 vf_service::net::Socket：析构自动关闭。本类是 raii.py 识别的唯一 socket 作用域，
// 所有 socket()/accept() 只能出现在这里的静态工厂体内，其余位置经工厂取得守卫。
struct SocketGuard {
    vf_service::net::Socket s = vf_service::net::kInvalidSocket;

    SocketGuard() = default;
    explicit SocketGuard(vf_service::net::Socket s_) : s(s_) {}
    ~SocketGuard() {
        if (s != vf_service::net::kInvalidSocket) vf_service::net::closeSocket(s);
    }
    SocketGuard(const SocketGuard&) = delete;
    SocketGuard& operator=(const SocketGuard&) = delete;
    SocketGuard(SocketGuard&& other) noexcept : s(other.s) { other.s = vf_service::net::kInvalidSocket; }
    SocketGuard& operator=(SocketGuard&& other) noexcept {
        if (this != &other) {
            if (s != vf_service::net::kInvalidSocket) vf_service::net::closeSocket(s);
            s = other.s;
            other.s = vf_service::net::kInvalidSocket;
        }
        return *this;
    }
    void release() { s = vf_service::net::kInvalidSocket; }
    explicit operator bool() const { return s != vf_service::net::kInvalidSocket; }

    static SocketGuard createTcp(int family) {
        return SocketGuard(socket(family, SOCK_STREAM, IPPROTO_TCP));
    }
    static SocketGuard acceptFrom(vf_service::net::Socket listenSock, sockaddr* addr, vf_service::net::SockLen* len) {
        return SocketGuard(accept(listenSock, addr, len));
    }
};

// Winsock 运行时 RAII：WSAStartup/WsaCleanup 成对引用计数；声明顺序保证监听 socket 先析构再清理。
struct WsaGuard {
    bool ok = false;
    WsaGuard() { ok = vf_service::net::ensureRuntime(); }
    ~WsaGuard() {
        if (ok) vf_service::net::shutdownRuntime();
    }
    WsaGuard(const WsaGuard&) = delete;
    WsaGuard& operator=(const WsaGuard&) = delete;
};

void setSocketTimeouts(vf_service::net::Socket s, int timeoutMs) {
    const DWORD tv = static_cast<DWORD>(timeoutMs);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
}

bool sendAll(vf_service::net::Socket s, const std::string& data) {
    std::size_t sent = 0;
    while (sent < data.size()) {
        const std::ptrdiff_t w = vf_service::net::sendSome(s, data.data() + sent, data.size() - sent);
        if (w <= 0) return false;
        sent += static_cast<std::size_t>(w);
    }
    return true;
}

// 解析请求头与请求体。返回 0 表示解析成功；400 格式错误；408 超时；413 头部/体超限。
int readHttpRequest(vf_service::net::Socket s, HttpRequest& out) {
    std::string buf;
    char chunk[4096];
    // 慢滴保护：自收到首字节起算一个整体绝对截止时间，每次 recv 的超时按剩余时间收紧；
    // 保留单次 4s 超时兜底（无首字节连接不会无限等待）。
    std::chrono::steady_clock::time_point deadline{};
    bool clockStarted = false;
    auto recvChunk = [&]() -> int {
        if (clockStarted) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) return -2;
            const auto remainMs =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
            const int budget = static_cast<int>(std::max<long long>(1, std::min<long long>(kSocketTimeoutMs, remainMs)));
            setSocketTimeouts(s, budget);
        }
        const int n = recv(s, chunk, sizeof(chunk), 0);
        if (n > 0) {
            if (!clockStarted) {
                clockStarted = true;
                deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kRequestDeadlineMs);
            }
            return n;
        }
        if (clockStarted && std::chrono::steady_clock::now() >= deadline) return -2;
        return n;
    };

    std::size_t headerEnd = std::string::npos;
    for (;;) {
        headerEnd = buf.find("\r\n\r\n");
        if (headerEnd != std::string::npos) break;
        if (buf.size() > kMaxHeaderBytes) return 413;
        const int n = recvChunk();
        if (n == -2) return 408;
        if (n <= 0) return 400;
        buf.append(chunk, static_cast<std::size_t>(n));
    }
    if (headerEnd > kMaxHeaderBytes) return 413;

    const std::string head = buf.substr(0, headerEnd);
    std::string rest = buf.substr(headerEnd + 4);

    // 请求行：METHOD SP request-target SP HTTP/1.x
    const std::size_t firstLineEnd = head.find("\r\n");
    const std::string requestLine = head.substr(0, firstLineEnd);
    const std::size_t sp1 = requestLine.find(' ');
    const std::size_t sp2 = sp1 == std::string::npos ? std::string::npos : requestLine.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos || requestLine.find(' ', sp2 + 1) != std::string::npos) {
        return 400;
    }
    out.method = requestLine.substr(0, sp1);
    const std::string target = requestLine.substr(sp1 + 1, sp2 - sp1 - 1);
    const std::string version = requestLine.substr(sp2 + 1);
    if (out.method.empty() || target.empty() || target.front() != '/' || version.rfind("HTTP/1.", 0) != 0) {
        return 400;
    }
    const std::size_t qmark = target.find('?');
    if (qmark == std::string::npos) {
        out.path = target;
    } else {
        out.path = target.substr(0, qmark);
        out.query = target.substr(qmark + 1);
    }

    // 头字段：名小写存储；重复头直接拒绝（防 Host/Origin 多值歧义与请求走私）。
    std::size_t pos = firstLineEnd == std::string::npos ? head.size() : firstLineEnd + 2;
    while (pos < head.size()) {
        const std::size_t next = head.find("\r\n", pos);
        const std::string line = head.substr(pos, next == std::string::npos ? std::string::npos : next - pos);
        // 拒绝 obs-fold（行首空格/Tab 的续行）：其语义已被 RFC 7230 废弃，且可被用来绕过头解析分歧。
        if (!line.empty() && (line[0] == ' ' || line[0] == '\t')) return 400;
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos || colon == 0) return 400;
        const std::string name = toLowerAscii(trimAscii(line.substr(0, colon)));
        const std::string value = trimAscii(line.substr(colon + 1));
        std::string existing;
        if (name.empty() || out.header(name, existing)) return 400;
        out.headers.emplace_back(name, value);
        if (next == std::string::npos) break;
        pos = next + 2;
    }

    // 不支持分块传输；控制 API 不需要请求体，但按上限读完以保持连接语义清晰。
    std::string te;
    if (out.header("transfer-encoding", te)) return 400;
    std::string clStr;
    if (out.header("content-length", clStr)) {
        if (clStr.empty() || clStr.size() > 10) return 400;
        std::size_t len = 0;
        for (const char c : clStr) {
            if (c < '0' || c > '9') return 400;
            len = len * 10 + static_cast<std::size_t>(c - '0');
            if (len > kMaxBodyBytes) return 413;
        }
        while (rest.size() < len) {
            const int n = recvChunk();
            if (n == -2) return 408;
            if (n <= 0) return 400;
            rest.append(chunk, static_cast<std::size_t>(n));
            if (rest.size() > kMaxBodyBytes + 4096) return 413;
        }
        out.body = rest.substr(0, len);
    }
    return 0;
}

}  // namespace

struct ServiceGuardHttpServer::Impl {
    // 声明顺序：wsa_ 必须最先声明、最后析构，保证 socket 全部关闭后再 WSACleanup。
    WsaGuard wsa_;
    ServiceGuardCore& core_;
    GuardHttpConfig cfg_;
    std::string guardToken_;     // 磁盘持久 token 的内存快照（构造后只读）
    std::string sessionToken_;   // 进程内存短期会话（独立于持久 token）
    std::chrono::steady_clock::time_point sessionIssuedAt_;
    mutable std::mutex errorMu_;
    std::string lastError_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stopping_{false};
    std::atomic<std::uint16_t> boundPort_{0};
    vf_service::net::Socket listenHandle_ = vf_service::net::kInvalidSocket;
    std::thread acceptThread_;

    Impl(ServiceGuardCore& core, GuardHttpConfig cfg)
        : core_(core), cfg_(std::move(cfg)), sessionIssuedAt_(std::chrono::steady_clock::now()) {
        guardToken_ = core_.guardToken();
        // 会话 token 独立 CSPRNG 生成（64 位 hex）；生成失败时留空 ⇒ 会话入口 fail-closed。
        sessionToken_ = randomHexToken(kSessionTokenBytes);
        if (sessionToken_ == guardToken_) sessionToken_.clear();
    }

    ~Impl() {
        stop();
    }

    std::uint16_t boundPort() const { return boundPort_.load(); }
    std::string sessionTokenForConsole() const { return sessionToken_; }
    std::string lastError() const {
        std::lock_guard<std::mutex> lk(errorMu_);
        return lastError_;
    }

    void setLastError(const std::string& message) {
        std::lock_guard<std::mutex> lk(errorMu_);
        lastError_ = message;
    }

    bool fail(std::string* errorOut, const std::string& message) {
        setLastError(message);
        if (errorOut) *errorOut = message;
        return false;
    }

    bool start(std::string* errorOut) {
        if (running_.load()) {
            setLastError("");
            if (errorOut) errorOut->clear();
            return true;
        }
        if (!wsa_.ok) return fail(errorOut, "wsa_startup_failed");
        if (sessionToken_.empty()) return fail(errorOut, "session_token_unavailable");
        // 仅回环校验必须发生在建 socket 之前：拒绝的主机不得留下任何半初始化句柄。
        if (!isAllowedLoopbackBindHost(cfg_.bindHost)) return fail(errorOut, "bind_host_not_loopback");

        SocketGuard guard = SocketGuard::createTcp(AF_INET);
        if (!guard) return fail(errorOut, "socket_create_failed");
        const vf_service::net::Socket s = guard.s;
        // Windows 用 SO_EXCLUSIVEADDRUSE 而不是 SO_REUSEADDR：禁止其他进程共享/劫持同一端口
        // （Windows 的 SO_REUSEADDR 语义允许抢占绑定，与 POSIX 不同）。
#ifdef _WIN32
        const int exclusive = 1;
        setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive),
                   sizeof(exclusive));
#else
        const int reuse = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
#endif

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(cfg_.port);
        if (inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) != 1) {
            return fail(errorOut, "loopback_addr_invalid");
        }
        if (bind(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
            return fail(errorOut, "bind_failed code=" + std::to_string(vf_service::net::lastError()));
        }
        if (listen(s, kAcceptBacklog) != 0) {
            return fail(errorOut, "listen_failed code=" + std::to_string(vf_service::net::lastError()));
        }
        sockaddr_in actual{};
        vf_service::net::SockLen actualLen = sizeof(actual);
        if (getsockname(s, reinterpret_cast<sockaddr*>(&actual), &actualLen) != 0) {
            return fail(errorOut, "getsockname_failed code=" + std::to_string(vf_service::net::lastError()));
        }
        const std::uint16_t actualPort = ntohs(actual.sin_port);
        if (actualPort == 0) return fail(errorOut, "bound_port_invalid");

        listenHandle_ = s;
        boundPort_.store(actualPort);
        stopping_.store(false);
        running_.store(true);
        try {
            acceptThread_ = std::thread([this, s] { acceptLoop(s); });
        } catch (...) {
            running_.store(false);
            stopping_.store(true);
            boundPort_.store(0);
            listenHandle_ = vf_service::net::kInvalidSocket;
            return fail(errorOut, "accept_thread_start_failed");
        }
        guard.release();  // 所有权移交 listenHandle_（stop() 负责唤醒并关闭）
        setLastError("");
        if (errorOut) errorOut->clear();
        return true;
    }

    void stop() {
        running_.store(false);
        stopping_.store(true);
        // 先 join 再关监听 socket：Windows 上跨线程 closesocket 不能可靠唤醒阻塞中的 accept
        // （实测会永远卡在 join），故 accept 循环改用带超时的 select 轮询退出标志，
        // 保证 stop() 最迟一个轮询周期内返回；join 后单线程释放监听 socket。
        if (acceptThread_.joinable()) acceptThread_.join();
        const vf_service::net::Socket ls = listenHandle_;
        listenHandle_ = vf_service::net::kInvalidSocket;
        if (ls != vf_service::net::kInvalidSocket) {
            SocketGuard guard(ls);
            vf_service::net::shutdownBoth(guard.s);
            // guard 析构关闭监听 socket
        }
        boundPort_.store(0);
    }

    void acceptLoop(vf_service::net::Socket ls) {
        while (!stopping_.load()) {
            // 短超时 select 代替阻塞 accept：既能在 stop 时快速醒来，也避免关闭他人正在阻塞的 socket。
            fd_set readSet;
            FD_ZERO(&readSet);
            FD_SET(ls, &readSet);
            timeval tv{};
            tv.tv_sec = 0;
            tv.tv_usec = 100 * 1000;
            const int ready = select(0, &readSet, nullptr, nullptr, &tv);
            if (ready < 0) {
                // select 失败（如监听 socket 被异常关闭）时退避，避免忙转占满 CPU。
                if (stopping_.load()) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(kAcceptRetryMs));
                continue;
            }
            if (ready == 0) {
                if (stopping_.load()) break;
                continue;
            }
            if (!FD_ISSET(ls, &readSet)) continue;
            sockaddr_in caddr{};
            vf_service::net::SockLen clen = sizeof(caddr);
            SocketGuard conn = SocketGuard::acceptFrom(ls, reinterpret_cast<sockaddr*>(&caddr), &clen);
            if (!conn) {
                if (stopping_.load()) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(kAcceptRetryMs));
                continue;
            }
            handleConnection(conn);
            // conn 在此析构关闭；单线程顺序处理，控制动作天然串行（无锁竞争风险）。
        }
    }

    void handleConnection(SocketGuard& conn) {
        const vf_service::net::Socket s = conn.s;
        setSocketTimeouts(s, kSocketTimeoutMs);
        HttpRequest req;
        const int parseStatus = readHttpRequest(s, req);
        HttpResponse resp;
        if (parseStatus == 0) {
            resp = route(req);
        } else if (parseStatus == 413) {
            resp = jsonError(413, "payload_too_large");
        } else if (parseStatus == 408) {
            resp = jsonError(408, "request_timeout");
        } else {
            resp = jsonError(400, "bad_request");
        }
        sendAll(s, buildRawResponse(resp));
        vf_service::net::shutdownBoth(s);
    }

    // 405 必须带 Allow 头（RFC 7231），按路由给出唯一允许的方法。
    HttpResponse methodNotAllowed(const std::string& allow) {
        HttpResponse resp = jsonError(405, "method_not_allowed");
        resp.extraHeaders.emplace_back("Allow", allow);
        return resp;
    }

    bool sessionValid(const std::string& candidate) const {
        if (candidate.empty() || sessionToken_.empty() || cfg_.sessionTtlMs <= 0) return false;
        if (!constantTimeEquals(candidate, sessionToken_)) return false;
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - sessionIssuedAt_)
                                   .count();
        return elapsedMs >= 0 && elapsedMs <= cfg_.sessionTtlMs;
    }

    bool authenticated(const HttpRequest& req) const {
        std::string tokenValue;
        if (req.header("x-vf-guard-token", tokenValue)) {
            const std::string trimmed = trimAscii(tokenValue);
            if (!guardToken_.empty() && constantTimeEquals(trimmed, guardToken_)) return true;
        }
        std::string cookie;
        if (req.header("cookie", cookie)) {
            const std::string session = cookieValue(cookie, "vf_guard_session");
            if (sessionValid(session)) return true;
        }
        return false;
    }

    // 写操作 Host 校验：必须是回环主机；带端口时端口必须等于当前监听端口。
    bool hostHeaderAllowed(const HttpRequest& req) const {
        std::string host;
        if (!req.header("host", host)) return false;
        host = toLowerAscii(trimAscii(host));
        std::string name = host;
        std::string portPart;
        bool hasPort = false;
        const std::size_t colon = host.rfind(':');
        if (colon != std::string::npos) {
            name = host.substr(0, colon);
            portPart = host.substr(colon + 1);
            hasPort = true;
        }
        if (name != "127.0.0.1" && name != "localhost") return false;
        if (hasPort) {
            if (portPart.empty() || portPart.size() > 5) return false;
            for (const char c : portPart) {
                if (c < '0' || c > '9') return false;
            }
            if (static_cast<unsigned long>(std::strtoul(portPart.c_str(), nullptr, 10)) !=
                static_cast<unsigned long>(boundPort_.load())) {
                return false;
            }
        }
        return true;
    }

    // 写操作来源判定（对齐 W1-1 决策树）：
    //  Host 必须回环；Sec-Fetch-Site 存在时仅拒绝 cross-site；否则若带 Origin 必须精确同源；
    //  两类来源头都缺失（curl/服务端客户端，携持久 token）放行。
    bool writeOriginAllowed(const HttpRequest& req) const {
        if (!hostHeaderAllowed(req)) return false;
        std::string secFetchSite;
        if (req.header("sec-fetch-site", secFetchSite)) {
            return toLowerAscii(trimAscii(secFetchSite)) != "cross-site";
        }
        std::string origin;
        if (req.header("origin", origin)) {
            const std::string normalized = toLowerAscii(trimAscii(origin));
            const std::uint16_t port = boundPort_.load();
            const std::string portStr = std::to_string(port);
            if (normalized == "http://127.0.0.1:" + portStr || normalized == "http://localhost:" + portStr) {
                return true;
            }
            // 浏览器对默认端口 80 省略端口：此时接受无端口恒等 Origin。
            if (port == 80 && (normalized == "http://127.0.0.1" || normalized == "http://localhost")) return true;
            return false;
        }
        return true;
    }

    HttpResponse handlePage(const HttpRequest& req) {
        if (req.method != "GET") return methodNotAllowed("GET");
        bool authed = false;
        std::string session;
        // ?session= 存在但无效/过期时回退检查会话 Cookie：过期书签不应误拒已登录浏览器。
        if (queryParam(req.query, "session", session)) {
            authed = sessionValid(session);
        }
        if (!authed) {
            std::string cookie;
            if (req.header("cookie", cookie)) {
                authed = sessionValid(cookieValue(cookie, "vf_guard_session"));
            }
        }
        if (!authed) return jsonError(401, "unauthorized");

        HttpResponse resp;
        resp.status = 200;
        resp.contentType = "text/html; charset=utf-8";
        resp.body = kAdminPageHtml;
        resp.extraHeaders.emplace_back("X-Frame-Options", "DENY");
        resp.extraHeaders.emplace_back(
            "Content-Security-Policy",
            "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; "
            "connect-src 'self'; frame-ancestors 'none'");
        resp.extraHeaders.emplace_back("Referrer-Policy", "no-referrer");
        const long long maxAgeSec = std::max<long long>(1, cfg_.sessionTtlMs / 1000);
        resp.extraHeaders.emplace_back(
            "Set-Cookie",
            "vf_guard_session=" + sessionToken_ + "; HttpOnly; SameSite=Strict; Path=/; Max-Age=" +
                std::to_string(maxAgeSec));
        return resp;
    }

    HttpResponse handleLogs(const HttpRequest& req) {
        std::size_t tail = kDefaultLogTailLines;
        std::string value;
        if (queryParam(req.query, "tail", value)) {
            if (value.empty() || value.size() > 9) return jsonError(400, "bad_request");
            std::size_t n = 0;
            for (const char c : value) {
                if (c < '0' || c > '9') return jsonError(400, "bad_request");
                n = n * 10 + static_cast<std::size_t>(c - '0');
            }
            tail = n;
        }
        // 夹到 1..1000：tail=0 与 tail=1 等价，避免 0 语义在调用方之间分叉；上限与核心 tailLogs 一致。
        if (tail < 1) tail = 1;
        if (tail > kMaxLogTailLines) tail = kMaxLogTailLines;

        const std::vector<std::string> lines = core_.tailLogs(tail);
        std::string body = "{\"ok\":true,\"lines\":[";
        for (std::size_t i = 0; i < lines.size(); ++i) {
            if (i > 0) body += ",";
            body += "\"";
            body += jsonEscape(redactSecret(lines[i], guardToken_));
            body += "\"";
        }
        body += "]}";
        return jsonResponse(200, body);
    }

    HttpResponse handleEngineStart(const HttpRequest& req) {
        if (req.method != "POST") return methodNotAllowed("POST");
        if (!authenticated(req)) return jsonError(401, "unauthorized");
        if (!writeOriginAllowed(req)) return jsonError(403, "forbidden_origin");
        if (!core_.startEngine()) return jsonError(500, "start_failed");
        return jsonResponse(200, statusJson(core_.snapshot(), boundPort_.load()));
    }

    HttpResponse handleEngineStop(const HttpRequest& req) {
        if (req.method != "POST") return methodNotAllowed("POST");
        if (!authenticated(req)) return jsonError(401, "unauthorized");
        if (!writeOriginAllowed(req)) return jsonError(403, "forbidden_origin");
        if (!core_.stopEngine(cfg_.engineStopTimeoutMs)) return jsonError(500, "stop_failed");
        return jsonResponse(200, statusJson(core_.snapshot(), boundPort_.load()));
    }

    HttpResponse handleEngineRestart(const HttpRequest& req) {
        if (req.method != "POST") return methodNotAllowed("POST");
        if (!authenticated(req)) return jsonError(401, "unauthorized");
        if (!writeOriginAllowed(req)) return jsonError(403, "forbidden_origin");
        if (!core_.restartEngine(cfg_.engineStopTimeoutMs)) return jsonError(500, "restart_failed");
        return jsonResponse(200, statusJson(core_.snapshot(), boundPort_.load()));
    }

    HttpResponse route(const HttpRequest& req) {
        if (req.path == "/") return handlePage(req);
        if (req.path == "/api/guard/status") {
            if (req.method != "GET") return methodNotAllowed("GET");
            if (!authenticated(req)) return jsonError(401, "unauthorized");
            return jsonResponse(200, statusJson(core_.snapshot(), boundPort_.load()));
        }
        if (req.path == "/api/guard/logs") {
            if (req.method != "GET") return methodNotAllowed("GET");
            if (!authenticated(req)) return jsonError(401, "unauthorized");
            return handleLogs(req);
        }
        if (req.path == "/api/guard/engine/start") return handleEngineStart(req);
        if (req.path == "/api/guard/engine/stop") return handleEngineStop(req);
        if (req.path == "/api/guard/engine/restart") return handleEngineRestart(req);
        return jsonError(404, "not_found");
    }
};

#else  // 非 Windows：最小桩（仅保证本 TU 误编入其它平台时链接可过；Windows 专属目标才编本文件）。

struct ServiceGuardHttpServer::Impl {
    ServiceGuardCore& core;
    GuardHttpConfig cfg;
    Impl(ServiceGuardCore& c, GuardHttpConfig g) : core(c), cfg(std::move(g)) {}
    bool start(std::string* errorOut) {
        if (errorOut) *errorOut = "windows_only";
        return false;
    }
    void stop() {}
    std::uint16_t boundPort() const { return 0; }
    std::string sessionTokenForConsole() const { return {}; }
    std::string lastError() const { return "windows_only"; }
};

#endif  // _WIN32

ServiceGuardHttpServer::ServiceGuardHttpServer(ServiceGuardCore& core, GuardHttpConfig cfg)
    : impl_(std::make_unique<Impl>(core, std::move(cfg))) {}

ServiceGuardHttpServer::~ServiceGuardHttpServer() = default;

bool ServiceGuardHttpServer::start(std::string* errorOut) {
    return impl_->start(errorOut);
}

void ServiceGuardHttpServer::stop() {
    impl_->stop();
}

std::uint16_t ServiceGuardHttpServer::boundPort() const {
    return impl_->boundPort();
}

std::string ServiceGuardHttpServer::sessionTokenForConsole() const {
    return impl_->sessionTokenForConsole();
}

std::string ServiceGuardHttpServer::consoleSessionLink() const {
    return "http://127.0.0.1:" + std::to_string(impl_->boundPort()) + "/?session=" +
           impl_->sessionTokenForConsole();
}

std::string ServiceGuardHttpServer::lastError() const {
    return impl_->lastError();
}

}  // namespace vf_service::guard
