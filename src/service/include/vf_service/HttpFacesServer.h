#pragma once


#include "Compat.h"
#include "ConnectionQuota.h"
#include "HttpFacesServerPath.h"
#include "JsonLite.h"
#include "ScopedTokenRegistry.h"
#include "StreamSessionRunner.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace vf_service {

class EndpointRegistry;
class EventLogger;
class FramePipeline;
class WinJsonConfigStore;
class AssistantStore;
class AssistantWsHub;
class WeatherFetcher;
class AssistantFrameRateLimiter;
// Task W2-3：服务管理端点转调 vf_service_guard 的客户端。
class ServiceGuardClient;

class HttpFacesServer {
public:
    HttpFacesServer();
    ~HttpFacesServer();

    // M4-2b：bindHost 默认回环；非回环（含 0.0.0.0 / ::）时必须有非空 Bearer token，
    // 否则 start 直接返回 false（lastStartErrorCode()=="insecure_non_loopback_without_token"）。
    bool start(FramePipeline* pipe, EventLogger* events, int port, WinJsonConfigStore* settings,
               const std::string& bindHost = "127.0.0.1");
    void stop();

    // 最近一次 start 失败原因码（空 = 无失败）；供入口决定是否非零退出与落事件。
    std::string lastStartErrorCode() const { return lastStartErrorCode_; }

    // ──── 公共类型（端点注册表等外部组件可引用） ──────────────
public:
    struct HttpRequest {
        std::string method;
        std::string path;
        std::string query;
        std::string httpVersion;
        std::vector<std::pair<std::string, std::string>> headers;
        std::string body;
    };

    struct HttpResponse {
        int status = 200;
        std::string reason = "OK";
        std::string contentType = "application/json; charset=utf-8";
        std::vector<std::pair<std::string, std::string>> headers;
        std::string body;
        bool close = true;
    };

    // A1-1（auth-model.md §9）：绑定 L0/L1 作用域 Token 注册表；nullptr = 仅环境变量 Admin 凭据。
    void setScopedTokenRegistry(ScopedTokenRegistry* scopedTokens) { scopedTokens_ = scopedTokens; }
    // A1-1（auth-model.md §9.3）：/ws/assistant 握手处理器（双向 PSK 握手由 WS 引擎安装）。
    using WsAssistantHandler = std::function<HttpResponse(const HttpRequest&)>;
    void setWsAssistantHandler(WsAssistantHandler handler) { wsAssistantHandler_ = std::move(handler); }
    // A1-3：/ws/assistant 会话接管处理器（升级后直接接管 socket 读写，返回即由 handleClient 关闭）。
    using WsAssistantSessionHandler = std::function<void(std::uintptr_t sock, const HttpRequest& req)>;
    void setWsAssistantSessionHandler(WsAssistantSessionHandler handler) {
        wsAssistantSessionHandler_ = std::move(handler);
    }
    // A2-3：助手 REST API 依赖注入（均可选；为空时对应端点返回 503 或空列表）。
    void setAssistantStore(AssistantStore* store) { assistantStore_ = store; }
    void setAssistantWsHub(AssistantWsHub* hub) { wsHub_ = hub; }
    void setAssistantWeatherFetcher(WeatherFetcher* fetcher) { weatherFetcher_ = fetcher; }
    // Task W2-3：服务管理端点客户端注入（nullptr 或未配置 → 503 service_guard_unavailable）。
    void setServiceGuardClient(ServiceGuardClient* client) { serviceGuardClient_ = client; }

    // 统一 JSON Envelope 响应工厂（Task W2-3 起对外公开，供 ServiceManageHandlers 复用同一形状）。
    static HttpResponse jsonOk(const std::string& bodyJson);
    static HttpResponse jsonOk(JsonValue data);
    static HttpResponse jsonErr(int httpStatus, const std::string& code, const std::string& message,
                                const std::vector<std::string>& details = {});

    // ──── 有界客户端线程池（Q-CQ-B06-017）────────────────
    // 回收机制：每个客户端连接占一个 std::thread；线程体结束后置 done 标志，
    // 由 add() 之后的 reclaimFinished() 及时 join 并移除，避免已完成连接的
    // 线程句柄（OS thread handle）随请求总量无限累积。
    // 不变量：每次 reclaimFinished() 之后，池中仅存"仍在运行"的客户端线程，
    // 其数量 ≤ 并发连接上限（ConnectionQuota.max），故长期有界、峰值后回落。
    class ClientThreadPool {
    public:
        using DoneFlag = std::shared_ptr<std::atomic<bool>>;

        // 登记线程及其完成标志（线程体结束时应置 *done = true）。
        // done 先于线程体创建，供 acceptLoop 注入 lambda 捕获。
        void add(std::thread t, DoneFlag done) {
            std::lock_guard<std::mutex> lk(mu_);
            threads_.push_back({std::move(t), std::move(done)});
        }

        // 回收已完成线程（join 并移除），返回回收数量。
        // join 在锁外执行：持锁等待线程退出会阻塞 add()/size()，导致 acceptLoop 停滞。
        std::size_t reclaimFinished() {
            std::vector<std::thread> done;
            {
                std::lock_guard<std::mutex> lk(mu_);
                for (auto it = threads_.begin(); it != threads_.end();) {
                    if (it->done->load() && it->th.joinable()) {
                        done.push_back(std::move(it->th));
                        it = threads_.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            for (auto& t : done) t.join();
            return done.size();
        }

        std::size_t size() const {
            std::lock_guard<std::mutex> lk(mu_);
            return threads_.size();
        }

        // 停止：join 全部线程并清空。stop() 已先等待 activeClients_==0，
        // 此时所有线程体均已返回（done==true），join 不会阻塞。
        void joinAll() {
            std::vector<std::thread> all;
            {
                std::lock_guard<std::mutex> lk(mu_);
                for (auto& r : threads_) {
                    if (r.th.joinable()) all.push_back(std::move(r.th));
                }
                threads_.clear();
            }
            for (auto& t : all) t.join();
        }

    private:
        struct Record {
            std::thread th;
            DoneFlag done;
        };
        std::vector<Record> threads_;
        mutable std::mutex mu_;
    };

    // ──── 测试诊断接口（Q-CQ-B06-017）──────────────────
    // 当前跟踪的客户端线程数（运行中 + 已完成未回收）；等价于未回收线程句柄数。
    std::size_t clientThreadCount() const { return clientThreads_.size(); }
    // 当前活动客户端连接数（尚未完成请求处理的连接）。
    int activeClientCount() const { return activeClients_.load(); }

private:
    void acceptLoop();
    void handleClient(std::uintptr_t sock);
    bool readRequest(std::uintptr_t sock, HttpRequest& out, std::string& err);
    bool writeResponse(std::uintptr_t sock, const HttpResponse& resp);
    bool writeRaw(std::uintptr_t sock, const void* data, std::size_t n);

    // R-06：已认证调用方身份（审计归属与 L1 能力位判定），由 authorizeRequest 填充并逐层透传。
    struct CallerIdentity {
        AuthScope scope = AuthScope::Admin;
        std::string label;
        std::string tokenId;
        bool allowPublicLockscreen = false;
    };

    HttpResponse handleRequest(const HttpRequest& req, const CallerIdentity& caller);
    HttpResponse handleApi(const HttpRequest& req, const CallerIdentity& caller);
    HttpResponse handleStaticOrFallback(const HttpRequest& req);

    // ──── HTTP 认证授权（S-SEC-B09-001，规格见 docs/security/auth-model.md）────
    // A1-1：认证并解析作用域（Admin 环境变量 / L0-L1 注册表 / 匿名 / WsPskOnly）。
    // R-06：同时回填调用方 label / tokenId / allowPublicLockscreen。
    bool authorizeRequest(const HttpRequest& req, CallerIdentity& caller) const;
    // 匿名白名单：非 /api 前缀（静态文件）与 /api/v1/health、/api/v1/acceleration。
    bool isAnonymousPath(const std::string& path) const;
    // 401 统一响应：与既有 jsonErr 格式一致，不发送 WWW-Authenticate（规格 §3.4）。
    static HttpResponse unauthorizedResponse();

    // ──── 跨站请求伪造（CSRF）防护（S-SEC-B09-004，规格见 docs/security/auth-model.md §3.5）────
    // 写方法（POST/PUT/DELETE）的跨站判定：Sec-Fetch-Site: cross-site 或跨站 Origin → false。
    // 读方法恒 true；Origin/Sec-Fetch-Site 均缺失（curl/API 客户端/旧浏览器）→ true（兼容）。
    bool csrfCheckPasses(const HttpRequest& req) const;
    // 403 统一响应：与 jsonErr 格式一致，不回显请求中的 Origin/token（脱敏纪律 §6）。
    static HttpResponse crossSiteForbiddenResponse();

    // 流式会话运行器
    StreamSessionRunner streamRunner_;

    // 端点注册表（替代 kRoutes + Route 表）
    std::unique_ptr<EndpointRegistry> registry_;

    std::atomic<bool> running_{false};
    FramePipeline* pipe_ = nullptr;
    EventLogger* events_ = nullptr;
    WinJsonConfigStore* settings_ = nullptr;
    int port_ = 0;
    // M4-2b：监听绑定地址（小写；默认 127.0.0.1）。Host/CSRF 判定按绑定模式分派（auth-model §3.6）。
    std::string bindHost_ = "127.0.0.1";
    std::string lastStartErrorCode_;

    // Bearer token：start() 从环境变量 RK_WCFR_HTTP_AUTH_TOKEN 读取一次；空=认证未启用。
    // 不落日志/响应体（脱敏纪律，规格 §6）。
    std::string authToken_;

    // A1-1：L0/L1 作用域 Token 注册表（可为空）与 /ws/assistant 握手处理器（可为空）。
    ScopedTokenRegistry* scopedTokens_ = nullptr;
    WsAssistantHandler wsAssistantHandler_;
    WsAssistantSessionHandler wsAssistantSessionHandler_;
    // A2-3：助手 REST API 依赖。
    AssistantStore* assistantStore_ = nullptr;
    AssistantWsHub* wsHub_ = nullptr;
    WeatherFetcher* weatherFetcher_ = nullptr;
    std::unique_ptr<AssistantFrameRateLimiter> frameRateLimiter_;
    // Task W2-3：服务管理端点客户端（默认空 → 503 service_guard_unavailable）。
    ServiceGuardClient* serviceGuardClient_ = nullptr;

    std::thread acceptThread_;
    std::uintptr_t listenSock_ = 0;
    std::filesystem::path docRoot_;
    StaticFileRoot staticRoot_;
    std::mutex clientMu_;

    static constexpr int MAX_CONCURRENT_CONNECTIONS = 64;
    ConnectionQuota quota_{MAX_CONCURRENT_CONNECTIONS};
    std::vector<std::uintptr_t> clientSocks_;
    std::atomic<int> activeClients_{0};
    std::mutex stopMu_;
    std::condition_variable stopCv_;

    // 客户端线程池（替代裸 vector + 独立 mutex）：add 后立即回收已完成线程，
    // 保证线程/句柄长期有界、不随请求总量线性增长。
    ClientThreadPool clientThreads_;
    std::atomic<bool> serverStopping_{false};
};

}  // namespace vf_service

