#include "vf_service/AssistantHttpHandlers.h"

#include "vf_service/AssistantCrypto.h"
#include "vf_service/AssistantStore.h"
#include "vf_service/AssistantWsHub.h"
#include "vf_service/EventLogger.h"
#include "vf_service/FramePipeline.h"
#include "vf_service/JsonLite.h"
#include "vf_service/WeatherFetcher.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace vf_service {

AssistantFrameRateLimiter::AssistantFrameRateLimiter(std::chrono::milliseconds minInterval)
    : minInterval_(minInterval) {}

bool AssistantFrameRateLimiter::tryAcquire() {
    std::lock_guard<std::mutex> lock(mu_);
    const auto now = clock_ ? clock_() : std::chrono::steady_clock::now();
    if (hasLast_ && (now - last_) < minInterval_) return false;
    last_ = now;
    hasLast_ = true;
    return true;
}

void AssistantFrameRateLimiter::reset() {
    std::lock_guard<std::mutex> lock(mu_);
    hasLast_ = false;
}

void AssistantFrameRateLimiter::setClockForTesting(std::function<std::chrono::steady_clock::time_point()> clock) {
    std::lock_guard<std::mutex> lock(mu_);
    clock_ = std::move(clock);
}

namespace handlers {
namespace {

using HttpResp = HttpFacesServer::HttpResponse;
using HttpReq = HttpFacesServer::HttpRequest;

constexpr std::size_t kMaxCardBodyBytes = 64 * 1024;
constexpr std::size_t kMaxCardPayloadBytes = 16 * 1024;
constexpr std::size_t kMaxStoredCards = 256;

std::string statusReason(int status) {
    switch (status) {
        case 200: return "OK";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 409: return "Conflict";
        case 413: return "Payload Too Large";
        case 429: return "Too Many Requests";
        case 500: return "Internal Server Error";
        case 503: return "Service Unavailable";
        default: return "Error";
    }
}

HttpResp okJson(JsonValue data) {
    JsonValue root = JsonValue::makeObject();
    root.o["ok"] = JsonValue::makeBool(true);
    root.o["data"] = std::move(data);
    HttpResp r;
    r.status = 200;
    r.reason = "OK";
    r.contentType = "application/json; charset=utf-8";
    r.body = toJsonString(root, false);
    r.headers.push_back({"X-Content-Type-Options", "nosniff"});
    r.headers.push_back({"X-Frame-Options", "DENY"});
    r.headers.push_back({"Content-Security-Policy", "default-src 'none'"});
    return r;
}

HttpResp errJson(int status, const std::string& code, const std::string& message) {
    JsonValue root = JsonValue::makeObject();
    root.o["ok"] = JsonValue::makeBool(false);
    JsonValue err = JsonValue::makeObject();
    err.o["code"] = JsonValue::makeString(code);
    err.o["message"] = JsonValue::makeString(message);
    root.o["error"] = std::move(err);
    HttpResp r;
    r.status = status;
    r.reason = statusReason(status);
    r.contentType = "application/json; charset=utf-8";
    r.body = toJsonString(root, false);
    r.headers.push_back({"X-Content-Type-Options", "nosniff"});
    r.headers.push_back({"X-Frame-Options", "DENY"});
    r.headers.push_back({"Content-Security-Policy", "default-src 'none'"});
    return r;
}

std::string sanitizeField(const std::string& raw, std::size_t maxLen = 128) {
    std::string out;
    out.reserve(std::min(raw.size(), maxLen));
    for (const char ch : raw) {
        if (out.size() >= maxLen) break;
        const auto c = static_cast<unsigned char>(ch);
        out.push_back((c < 0x20 || c == 0x7F) ? '_' : ch);
    }
    return out;
}

void auditLog(EndpointContext& ctx, const std::string& source, const std::string& action, const std::string& result,
              const std::string& detail = {}) {
    if (ctx.events == nullptr) return;
    std::string msg = "source=" + sanitizeField(source) + " action=" + sanitizeField(action, 64) +
                      " result=" + sanitizeField(result, 64);
    if (!detail.empty()) msg += " " + sanitizeField(detail, 256);
    ctx.events->append("assistant_audit", msg);
}

std::string randomUuidV4() {
    std::vector<std::uint8_t> rnd;
    std::string err;
    if (!randomBytes(16, rnd, err) || rnd.size() != 16) return {};
    rnd[6] = static_cast<std::uint8_t>((rnd[6] & 0x0F) | 0x40);
    rnd[8] = static_cast<std::uint8_t>((rnd[8] & 0x3F) | 0x80);
    static constexpr char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(32);
    for (std::uint8_t b : rnd) {
        hex.push_back(kHex[(b >> 4) & 0x0F]);
        hex.push_back(kHex[b & 0x0F]);
    }
    return hex.substr(0, 8) + "-" + hex.substr(8, 4) + "-" + hex.substr(12, 4) + "-" + hex.substr(16, 4) + "-" +
           hex.substr(20, 12);
}

std::string queryParam(const std::string& query, const std::string& key) {
    std::size_t pos = 0;
    while (pos <= query.size()) {
        const auto amp = query.find('&', pos);
        const std::string part = amp == std::string::npos ? query.substr(pos) : query.substr(pos, amp - pos);
        const auto eq = part.find('=');
        if (eq != std::string::npos && part.substr(0, eq) == key) return part.substr(eq + 1);
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return {};
}

bool parseBodyObject(const HttpReq& req, JsonValue& out) {
    if (req.body.empty()) return false;
    std::string err;
    if (!parseJson(req.body, out, err) || !out.isObject()) return false;
    return true;
}

std::string jStr(const JsonValue& obj, const char* key) {
    const JsonValue* v = obj.find(key);
    return (v && v->isString()) ? v->s : std::string();
}

std::string scopeToString(AuthScope scope) {
    switch (scope) {
        case AuthScope::L0Read: return "l0_read";
        case AuthScope::L1Write: return "l1_write";
        case AuthScope::Admin: return "admin";
        case AuthScope::Anonymous: return "anonymous";
        case AuthScope::WsPskOnly: return "ws_psk_only";
    }
    return "";
}

bool parseScope(const std::string& text, AuthScope& out) {
    if (text == "l0_read") {
        out = AuthScope::L0Read;
        return true;
    }
    if (text == "l1_write") {
        out = AuthScope::L1Write;
        return true;
    }
    return false;
}

bool isValidNodeId(const std::string& id) {
    if (id.empty() || id.size() > 64) return false;
    for (const char ch : id) {
        const bool ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                        ch == '_' || ch == '.' || ch == '-';
        if (!ok) return false;
    }
    return true;
}

JsonValue todoToApiJson(const TodoItem& t) {
    JsonValue o = JsonValue::makeObject();
    o.o["todo_id"] = JsonValue::makeString(t.todoId);
    o.o["title"] = JsonValue::makeString(t.title);
    o.o["note"] = JsonValue::makeString(t.note);
    o.o["completed"] = JsonValue::makeBool(t.completed);
    o.o["deleted"] = JsonValue::makeBool(t.deleted);
    o.o["doc_rev"] = JsonValue::makeNumber(static_cast<double>(t.docRev));
    o.o["last_writer"] = JsonValue::makeString(t.lastWriter);
    o.o["is_conflict_copy"] = JsonValue::makeBool(t.isConflictCopy);
    return o;
}

JsonValue cardToApiJson(const FeedCardEnvelope& c) {
    JsonValue o = JsonValue::makeObject();
    o.o["card_id"] = JsonValue::makeString(c.cardId);
    o.o["card_type"] = JsonValue::makeString(c.cardType);
    o.o["source"] = JsonValue::makeString(c.source);
    o.o["visibility"] = JsonValue::makeString(c.visibility);
    o.o["priority"] = JsonValue::makeNumber(static_cast<double>(c.priority));
    o.o["doc_rev"] = JsonValue::makeNumber(static_cast<double>(c.docRev));
    o.o["issued_utc_ms"] = JsonValue::makeNumber(static_cast<double>(c.issuedUtcMs));
    o.o["ttl_sec"] = JsonValue::makeNumber(static_cast<double>(c.ttlSec));
    o.o["title"] = JsonValue::makeString(c.title);
    o.o["summary"] = JsonValue::makeString(c.summary);
    JsonValue payload;
    std::string perr;
    if (!c.payloadJson.empty() && parseJson(c.payloadJson, payload, perr)) {
        o.o["payload"] = std::move(payload);
    } else if (c.payloadJson.empty()) {
        o.o["payload"] = JsonValue::makeObject();
    } else {
        o.o["payload"] = JsonValue::makeString(c.payloadJson);
    }
    return o;
}

JsonValue tokenToApiJson(const ScopedTokenInfo& t) {
    JsonValue o = JsonValue::makeObject();
    o.o["token_id"] = JsonValue::makeString(t.tokenId);
    o.o["scope"] = JsonValue::makeString(scopeToString(t.scope));
    o.o["label"] = JsonValue::makeString(t.label);
    o.o["revoked"] = JsonValue::makeBool(t.revoked);
    return o;
}

JsonValue policyToApiJson(const LockPolicyConfig& p) {
    JsonValue o = JsonValue::makeObject();
    JsonValue auth = JsonValue::makeArray();
    for (const auto& s : p.authorizedUserIds) auth.a.push_back(JsonValue::makeString(s));
    o.o["authorizedUserIds"] = std::move(auth);
    JsonValue pubC = JsonValue::makeArray();
    for (const auto& s : p.publicLockCardTypes) pubC.a.push_back(JsonValue::makeString(s));
    o.o["publicLockCardTypes"] = std::move(pubC);
    JsonValue mirror = JsonValue::makeArray();
    for (const auto& s : p.mirrorWhitelistPackages) mirror.a.push_back(JsonValue::makeString(s));
    o.o["mirrorWhitelistPackages"] = std::move(mirror);
    o.o["autoLockIdleSec"] = JsonValue::makeNumber(static_cast<double>(p.autoLockIdleSec));
    o.o["faceLockThreshold"] = JsonValue::makeNumber(p.faceLockThreshold);
    return o;
}

bool parseStringArray(const JsonValue& root, const char* key, std::vector<std::string>& out) {
    const JsonValue* v = root.find(key);
    if (!v) return true;  // 字段缺省 = 不改
    if (!v->isArray()) return false;
    std::vector<std::string> parsed;
    for (const auto& item : v->a) {
        if (!item.isString()) return false;
        parsed.push_back(item.s);
    }
    out = std::move(parsed);
    return true;
}

JsonValue nodesSnapshotToJson(const AssistantWsHub* hub) {
    JsonValue arr = JsonValue::makeArray();
    if (hub == nullptr) return arr;
    for (const auto& s : hub->getNodeConnectionSnapshots()) {
        JsonValue n = JsonValue::makeObject();
        n.o["node_id"] = JsonValue::makeString(s.nodeId);
        n.o["connected"] = JsonValue::makeBool(s.connected);
        n.o["handshake_complete"] = JsonValue::makeBool(s.handshakeComplete);
        n.o["last_tx_seq"] = JsonValue::makeNumber(static_cast<double>(s.lastTxSeq));
        n.o["last_rx_seq"] = JsonValue::makeNumber(static_cast<double>(s.lastRxSeq));
        arr.a.push_back(std::move(n));
    }
    return arr;
}

std::int64_t systemUtcMs() {
    return static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count());
}

}  // namespace

// ──── Admin ────────────────────────────────────────────────────

HttpResp handleAssistantListTokens(const HttpReq&, EndpointContext& ctx) {
    if (!ctx.scopedTokens) return errJson(503, "token_registry_unavailable", "Token 注册表未初始化");
    JsonValue arr = JsonValue::makeArray();
    for (const auto& info : ctx.scopedTokens->listTokens()) arr.a.push_back(tokenToApiJson(info));
    JsonValue d = JsonValue::makeObject();
    d.o["tokens"] = std::move(arr);
    return okJson(std::move(d));
}

HttpResp handleAssistantIssueToken(const HttpReq& req, EndpointContext& ctx) {
    if (!ctx.scopedTokens) return errJson(503, "token_registry_unavailable", "Token 注册表未初始化");
    JsonValue body;
    if (!parseBodyObject(req, body)) return errJson(400, "invalid_json", "请求体必须为 JSON 对象");
    AuthScope scope = AuthScope::L0Read;
    const std::string scopeText = jStr(body, "scope");
    if (!parseScope(scopeText, scope)) return errJson(400, "invalid_scope", "scope 仅支持 l0_read 或 l1_write");
    const std::string label = sanitizeField(jStr(body, "label"));
    std::string tokenPlain;
    std::string tokenId;
    std::string err;
    if (!ctx.scopedTokens->issueToken(scope, label, tokenPlain, tokenId, &err)) {
        return errJson(400, err.empty() ? "issue_failed" : err, "Token 签发失败");
    }
    if (!ctx.scopedTokens->saveAtomic(&err)) return errJson(500, "token_persist_failed", "Token 持久化失败");
    auditLog(ctx, "admin", "token_issue", "ok", "tokenId=" + tokenId + " scope=" + scopeText);
    JsonValue d = JsonValue::makeObject();
    d.o["token_id"] = JsonValue::makeString(tokenId);
    d.o["token"] = JsonValue::makeString(tokenPlain);
    d.o["scope"] = JsonValue::makeString(scopeText);
    d.o["label"] = JsonValue::makeString(label);
    return okJson(std::move(d));
}

HttpResp handleAssistantRevokeToken(const HttpReq& req, EndpointContext& ctx) {
    if (!ctx.scopedTokens) return errJson(503, "token_registry_unavailable", "Token 注册表未初始化");
    std::string tokenId;
    JsonValue body;
    if (parseBodyObject(req, body)) tokenId = jStr(body, "token_id");
    if (tokenId.empty()) tokenId = queryParam(req.query, "token_id");
    if (tokenId.empty()) return errJson(400, "missing_token_id", "缺少 token_id");
    std::string err;
    if (!ctx.scopedTokens->revokeToken(tokenId, &err)) return errJson(404, "token_not_found", "Token 不存在");
    if (!ctx.scopedTokens->saveAtomic(&err)) return errJson(500, "token_persist_failed", "Token 持久化失败");
    auditLog(ctx, "admin", "token_revoke", "ok", "tokenId=" + tokenId);
    JsonValue d = JsonValue::makeObject();
    d.o["token_id"] = JsonValue::makeString(tokenId);
    d.o["revoked"] = JsonValue::makeBool(true);
    return okJson(std::move(d));
}

HttpResp handleAssistantPutPin(const HttpReq& req, EndpointContext& ctx) {
    if (!ctx.assistantStore) return errJson(503, "assistant_store_unavailable", "助手存储未初始化");
    JsonValue body;
    if (!parseBodyObject(req, body)) return errJson(400, "invalid_json", "请求体必须为 JSON 对象");
    const std::string pin = jStr(body, "pin");
    if (pin.empty() || pin.size() > 64) return errJson(400, "invalid_pin", "PIN 长度非法");
    std::uint64_t version = 1;
    if (const JsonValue* v = body.find("version"); v && v->isNumber()) {
        const double d = v->n;
        if (d < 1 || d != std::floor(d) || d > 9007199254740991.0) {
            return errJson(400, "invalid_version", "version 必须为正整数");
        }
        version = static_cast<std::uint64_t>(d);
    } else {
        PinKdfEnvelope existing;
        version = ctx.assistantStore->getRegularPin(existing) ? existing.version + 1 : 1;
    }
    PinKdfEnvelope env;
    std::string err;
    if (!derivePinEnvelope(pin, version, false, env, err)) {
        return errJson(500, err.empty() ? "pin_derive_failed" : err, "PIN 派生失败");
    }
    if (!ctx.assistantStore->setRegularPin(env, &err)) {
        const int status = (err == "pin_version_downgrade") ? 409 : 400;
        return errJson(status, err.empty() ? "pin_update_failed" : err, "PIN 信封被拒绝");
    }
    if (!ctx.assistantStore->saveAtomic(&err)) {
        return errJson(500, "store_persist_failed", "存储落盘失败");
    }
    std::size_t delivered = 0;
    if (ctx.wsHub) {
        JsonValue msg = JsonValue::makeObject();
        msg.o["type"] = JsonValue::makeString("pin_update");
        msg.o["source"] = JsonValue::makeString("laptop");
        msg.o["pin_version"] = JsonValue::makeNumber(static_cast<double>(env.version));
        msg.o["is_emergency"] = JsonValue::makeBool(false);
        msg.o["kdf"] = JsonValue::makeString(env.kdf);
        msg.o["iterations"] = JsonValue::makeNumber(static_cast<double>(env.iterations));
        msg.o["salt_b64"] = JsonValue::makeString(env.saltB64);
        msg.o["hash_b64"] = JsonValue::makeString(env.hashB64);
        delivered = ctx.wsHub->broadcastEncrypted(toJsonString(msg));
    }
    auditLog(ctx, "admin", "pin_update", "ok",
             "version=" + std::to_string(version) + " delivered=" + std::to_string(delivered));
    JsonValue d = JsonValue::makeObject();
    d.o["version"] = JsonValue::makeNumber(static_cast<double>(env.version));
    d.o["kdf"] = JsonValue::makeString(env.kdf);
    d.o["iterations"] = JsonValue::makeNumber(static_cast<double>(env.iterations));
    d.o["delivered"] = JsonValue::makeNumber(static_cast<double>(delivered));
    return okJson(std::move(d));
}

HttpResp handleAssistantGetPolicy(const HttpReq&, EndpointContext& ctx) {
    if (!ctx.assistantStore) return errJson(503, "assistant_store_unavailable", "助手存储未初始化");
    return okJson(policyToApiJson(ctx.assistantStore->getPolicy()));
}

HttpResp handleAssistantPutPolicy(const HttpReq& req, EndpointContext& ctx) {
    if (!ctx.assistantStore) return errJson(503, "assistant_store_unavailable", "助手存储未初始化");
    JsonValue body;
    if (!parseBodyObject(req, body)) return errJson(400, "invalid_json", "请求体必须为 JSON 对象");
    LockPolicyConfig policy = ctx.assistantStore->getPolicy();
    if (!parseStringArray(body, "authorizedUserIds", policy.authorizedUserIds) ||
        !parseStringArray(body, "publicLockCardTypes", policy.publicLockCardTypes) ||
        !parseStringArray(body, "mirrorWhitelistPackages", policy.mirrorWhitelistPackages)) {
        return errJson(400, "invalid_policy", "策略数组字段必须为字符串数组");
    }
    if (const JsonValue* v = body.find("autoLockIdleSec")) {
        if (!v->isNumber() || v->n < 0 || v->n > 86400 || v->n != std::floor(v->n)) {
            return errJson(400, "invalid_policy", "autoLockIdleSec 必须为 [0, 86400] 整数");
        }
        policy.autoLockIdleSec = static_cast<int>(v->n);
    }
    if (const JsonValue* v = body.find("faceLockThreshold")) {
        if (!v->isNumber() || v->n < 0.0 || v->n > 1.0) {
            return errJson(400, "invalid_policy", "faceLockThreshold 必须在 [0,1]");
        }
        policy.faceLockThreshold = v->n;
    }
    std::string err;
    if (!ctx.assistantStore->setPolicy(policy, &err)) {
        return errJson(400, err.empty() ? "invalid_policy" : err, "策略无效");
    }
    if (!ctx.assistantStore->saveAtomic(&err)) return errJson(500, "store_persist_failed", "存储落盘失败");
    if (ctx.wsHub) {
        JsonValue msg = JsonValue::makeObject();
        msg.o["type"] = JsonValue::makeString("policy_update");
        msg.o["source"] = JsonValue::makeString("laptop");
        msg.o["policy"] = policyToApiJson(policy);
        (void)ctx.wsHub->broadcastEncrypted(toJsonString(msg));
    }
    auditLog(ctx, "admin", "policy_update", "ok", "autoLockIdleSec=" + std::to_string(policy.autoLockIdleSec));
    return okJson(policyToApiJson(policy));
}

HttpResp handleAssistantListNodes(const HttpReq&, EndpointContext& ctx) {
    JsonValue d = JsonValue::makeObject();
    d.o["nodes"] = nodesSnapshotToJson(ctx.wsHub);
    return okJson(std::move(d));
}

// ──── L0 只读感知面 ────────────────────────────────────────────

HttpResp handleL0VisionFrame(const HttpReq&, EndpointContext& ctx) {
    if (!ctx.pipe) return errJson(503, "pipeline_unavailable", "Pipeline 不可用");
    if (ctx.pipe->isHeadlessMode()) return errJson(503, "headless_no_preview", "无头模式已禁用预览");
    if (ctx.frameRateLimiter && !ctx.frameRateLimiter->tryAcquire()) {
        return errJson(429, "rate_limited", "L0 视觉帧抓取过于频繁");
    }
    RenderState rs;
    const bool hasRenderState = ctx.pipe->tryGetRenderState(rs);
    const auto jpeg = ctx.pipe->getPreviewJpeg(80);
    if (!jpeg || jpeg->empty()) return errJson(503, "frame_unavailable", "暂无可用画面");

    HttpResp r;
    r.status = 200;
    r.reason = "OK";
    r.contentType = "image/jpeg";
    r.headers.push_back({"X-Assistant-Frame-Source", "laptop.local_pipeline"});
    r.headers.push_back({"X-Assistant-Frame-Seq", std::to_string(hasRenderState ? rs.frameSeq : 0)});
    r.headers.push_back({"X-Assistant-Frame-Width", std::to_string(hasRenderState ? rs.bgr.cols : 0)});
    r.headers.push_back({"X-Assistant-Frame-Height", std::to_string(hasRenderState ? rs.bgr.rows : 0)});
    r.headers.push_back({"X-Assistant-Frame-Timestamp100ns",
                         std::to_string(hasRenderState ? rs.timestamp100ns : std::uint64_t{0})});
    r.headers.push_back({"Cache-Control", "no-store"});
    r.headers.push_back({"X-Content-Type-Options", "nosniff"});
    r.body.assign(reinterpret_cast<const char*>(jpeg->data()), jpeg->size());
    return r;
}

HttpResp handleL0VisionEvents(const HttpReq&, EndpointContext& ctx) {
    if (!ctx.pipe) return errJson(503, "pipeline_unavailable", "Pipeline 不可用");
    FacesSnapshot snap;
    if (!ctx.pipe->snapshotFaces(snap)) return errJson(503, "frame_unavailable", "暂无可用帧");
    JsonValue d = JsonValue::makeObject();
    JsonValue frame = JsonValue::makeObject();
    frame.o["width"] = JsonValue::makeNumber(static_cast<double>(snap.frameWidth));
    frame.o["height"] = JsonValue::makeNumber(static_cast<double>(snap.frameHeight));
    frame.o["preview_width"] = JsonValue::makeNumber(static_cast<double>(snap.previewWidth));
    frame.o["preview_height"] = JsonValue::makeNumber(static_cast<double>(snap.previewHeight));
    frame.o["timestamp100ns"] = JsonValue::makeNumber(static_cast<double>(snap.timestamp100ns));
    frame.o["faces_seq"] = JsonValue::makeNumber(static_cast<double>(ctx.pipe->currentFacesSeq()));
    d.o["frame"] = std::move(frame);
    JsonValue events = JsonValue::makeArray();
    for (std::size_t i = 0; i < snap.faces.size(); ++i) {
        const auto& f = snap.faces[i];
        JsonValue e = JsonValue::makeObject();
        e.o["index"] = JsonValue::makeNumber(static_cast<double>(i));
        JsonValue rect = JsonValue::makeObject();
        rect.o["x"] = JsonValue::makeNumber(static_cast<double>(f.rect.x));
        rect.o["y"] = JsonValue::makeNumber(static_cast<double>(f.rect.y));
        rect.o["width"] = JsonValue::makeNumber(static_cast<double>(f.rect.width));
        rect.o["height"] = JsonValue::makeNumber(static_cast<double>(f.rect.height));
        e.o["rect"] = std::move(rect);
        e.o["confidence"] = JsonValue::makeNumber(f.confidence);
        e.o["accepted"] = JsonValue::makeBool(f.accepted);
        e.o["recognized"] = JsonValue::makeBool(f.accepted && !f.personId.empty());
        events.a.push_back(std::move(e));
    }
    d.o["events"] = std::move(events);
    d.o["nodes"] = nodesSnapshotToJson(ctx.wsHub);
    return okJson(std::move(d));
}

HttpResp handleL0Feed(const HttpReq&, EndpointContext& ctx) {
    if (!ctx.assistantStore && !ctx.weatherFetcher) {
        return errJson(503, "assistant_store_unavailable", "助手存储未初始化");
    }
    std::vector<FeedCardEnvelope> cards;
    if (ctx.assistantStore) cards = ctx.assistantStore->listCards(false);
    FeedCardEnvelope weatherCard;
    if (ctx.weatherFetcher && ctx.weatherFetcher->getCachedCard(weatherCard)) {
        auto it = std::find_if(cards.begin(), cards.end(),
                               [&](const FeedCardEnvelope& c) { return c.cardId == weatherCard.cardId; });
        if (it != cards.end()) {
            *it = weatherCard;
        } else {
            cards.push_back(weatherCard);
        }
    }
    JsonValue arr = JsonValue::makeArray();
    for (const auto& c : cards) arr.a.push_back(cardToApiJson(c));
    JsonValue d = JsonValue::makeObject();
    d.o["cards"] = std::move(arr);
    if (ctx.weatherFetcher) {
        d.o["weather_age_sec"] = JsonValue::makeNumber(static_cast<double>(ctx.weatherFetcher->monotonicAgeSec()));
    }
    return okJson(std::move(d));
}

HttpResp handleL0ListTodos(const HttpReq& req, EndpointContext& ctx) {
    if (!ctx.assistantStore) return errJson(503, "assistant_store_unavailable", "助手存储未初始化");
    const std::string inc = queryParam(req.query, "include_deleted");
    const bool includeDeleted = (inc == "1" || inc == "true");
    JsonValue arr = JsonValue::makeArray();
    for (const auto& t : ctx.assistantStore->listTodos(includeDeleted)) arr.a.push_back(todoToApiJson(t));
    JsonValue d = JsonValue::makeObject();
    d.o["todos"] = std::move(arr);
    return okJson(std::move(d));
}

// ──── L1 受限写入面 ────────────────────────────────────────────

HttpResp handleL1CreateCard(const HttpReq& req, EndpointContext& ctx) {
    if (!ctx.assistantStore) return errJson(503, "assistant_store_unavailable", "助手存储未初始化");
    if (req.body.size() > kMaxCardBodyBytes) return errJson(413, "payload_too_large", "请求体超过上限");
    JsonValue body;
    if (!parseBodyObject(req, body)) return errJson(400, "invalid_json", "请求体必须为 JSON 对象");

    const std::string source = sanitizeField(jStr(body, "source"));
    if (source.empty()) return errJson(400, "missing_source", "必须提供 source 来源标识");
    std::string cardType = jStr(body, "card_type");
    if (cardType.empty()) cardType = "custom";
    if (cardType.size() > 64) return errJson(400, "invalid_card_type", "card_type 过长");

    std::string visibility = jStr(body, "visibility");
    if (visibility.empty()) visibility = "private_unlocked";
    if (visibility != "private_unlocked" && visibility != "public_lockscreen") {
        return errJson(400, "invalid_visibility", "visibility 非法");
    }
    if (visibility == "public_lockscreen") {
        const LockPolicyConfig policy = ctx.assistantStore->getPolicy();
        const bool allowed = std::find(policy.publicLockCardTypes.begin(), policy.publicLockCardTypes.end(),
                                       cardType) != policy.publicLockCardTypes.end();
        if (!allowed) {
            auditLog(ctx, source, "card_create", "public_not_allowed", "cardType=" + cardType);
            return errJson(403, "public_visibility_not_allowed", "该 card_type 未被策略允许上锁屏");
        }
    }

    std::string cardId = jStr(body, "card_id");
    if (cardId.size() > 128) return errJson(400, "invalid_card_id", "card_id 过长");
    const auto existingCards = ctx.assistantStore->listCards(true);
    const FeedCardEnvelope* existing = nullptr;
    for (const auto& c : existingCards) {
        if (c.cardId == cardId && !cardId.empty()) {
            existing = &c;
            break;
        }
    }
    if (cardId.empty()) cardId = "card:" + randomUuidV4();
    if (existing == nullptr && existingCards.size() >= kMaxStoredCards) {
        auditLog(ctx, source, "card_create", "quota_exceeded");
        return errJson(429, "card_quota_exceeded", "卡片存储配额已满");
    }

    std::string payloadJson = "{}";
    if (const JsonValue* p = body.find("payload")) payloadJson = toJsonString(*p);
    if (payloadJson.size() > kMaxCardPayloadBytes) return errJson(413, "payload_too_large", "payload 超过上限");

    FeedCardEnvelope card;
    card.cardId = cardId;
    card.cardType = sanitizeField(cardType, 64);
    card.source = source;
    card.visibility = visibility;
    card.priority = 50;
    if (const JsonValue* v = body.find("priority"); v && v->isNumber()) {
        card.priority = static_cast<int>(std::llround(v->n));
    }
    card.ttlSec = 900;
    if (const JsonValue* v = body.find("ttl_sec"); v && v->isNumber()) {
        card.ttlSec = static_cast<int>(std::llround(v->n));
    }
    card.issuedUtcMs = systemUtcMs();
    if (const JsonValue* v = body.find("issued_utc_ms"); v && v->isNumber()) {
        card.issuedUtcMs = static_cast<std::int64_t>(std::llround(v->n));
    }
    card.docRev = existing ? existing->docRev + 1 : 1;
    if (const JsonValue* v = body.find("doc_rev"); v && v->isNumber()) {
        const long long rev = std::llround(v->n);
        card.docRev = rev > 0 ? static_cast<std::uint64_t>(rev) : 0;
    }
    card.title = jStr(body, "title");
    card.summary = jStr(body, "summary");
    card.payloadJson = payloadJson;

    std::string err;
    if (!ctx.assistantStore->upsertCard(card, &err)) {
        const int status = (err == "stale_doc_rev") ? 409 : 400;
        return errJson(status, err.empty() ? "card_upsert_failed" : err, "卡片写入失败");
    }
    if (!ctx.assistantStore->saveAtomic(&err)) return errJson(500, "store_persist_failed", "存储落盘失败");
    auditLog(ctx, source, "card_create", "ok", "cardId=" + cardId + " visibility=" + visibility + " cardType=" + card.cardType);
    return okJson(cardToApiJson(card));
}

HttpResp handleL1CreateTodo(const HttpReq& req, EndpointContext& ctx) {
    if (!ctx.assistantStore) return errJson(503, "assistant_store_unavailable", "助手存储未初始化");
    JsonValue body;
    if (!parseBodyObject(req, body)) return errJson(400, "invalid_json", "请求体必须为 JSON 对象");
    std::string todoId = jStr(body, "todo_id");
    if (!todoId.empty() && !isValidPersonId(todoId)) return errJson(400, "invalid_todo_id", "todo_id 非法");
    const std::string title = jStr(body, "title");
    if (title.empty()) return errJson(400, "missing_title", "title 不能为空");
    TodoItem existing;
    if (!todoId.empty() && ctx.assistantStore->getTodo(todoId, existing)) {
        return errJson(409, "todo_exists", "todo_id 已存在");
    }
    TodoItem todo;
    todo.todoId = todoId;
    todo.title = title;
    todo.note = jStr(body, "note");
    if (const JsonValue* v = body.find("completed"); v && v->isBool()) todo.completed = v->b;
    if (const JsonValue* v = body.find("deleted"); v && v->isBool()) todo.deleted = v->b;
    todo.lastWriter = "laptop";
    TodoItem saved;
    std::string err;
    if (!ctx.assistantStore->upsertLocalTodo(todo, saved, &err)) {
        return errJson(400, err.empty() ? "todo_create_failed" : err, "待办创建失败");
    }
    if (!ctx.assistantStore->saveAtomic(&err)) return errJson(500, "store_persist_failed", "存储落盘失败");
    auditLog(ctx, "l1_api", "todo_create", "ok", "todoId=" + saved.todoId);
    return okJson(todoToApiJson(saved));
}

HttpResp handleL1PatchTodo(const HttpReq& req, EndpointContext& ctx) {
    if (!ctx.assistantStore) return errJson(503, "assistant_store_unavailable", "助手存储未初始化");
    JsonValue body;
    if (!parseBodyObject(req, body)) return errJson(400, "invalid_json", "请求体必须为 JSON 对象");
    const std::string todoId = jStr(body, "todo_id");
    if (todoId.empty() || !isValidPersonId(todoId)) return errJson(400, "invalid_todo_id", "todo_id 非法");
    TodoItem todo;
    if (!ctx.assistantStore->getTodo(todoId, todo)) return errJson(404, "todo_not_found", "待办不存在");
    if (const JsonValue* v = body.find("title"); v && v->isString()) todo.title = v->s;
    if (const JsonValue* v = body.find("note"); v && v->isString()) todo.note = v->s;
    if (const JsonValue* v = body.find("completed"); v && v->isBool()) todo.completed = v->b;
    if (const JsonValue* v = body.find("deleted"); v && v->isBool()) todo.deleted = v->b;
    todo.lastWriter = "laptop";
    TodoItem saved;
    std::string err;
    if (!ctx.assistantStore->upsertLocalTodo(todo, saved, &err)) {
        return errJson(400, err.empty() ? "todo_update_failed" : err, "待办更新失败");
    }
    if (!ctx.assistantStore->saveAtomic(&err)) return errJson(500, "store_persist_failed", "存储落盘失败");
    auditLog(ctx, "l1_api", "todo_update", "ok", "todoId=" + saved.todoId);
    return okJson(todoToApiJson(saved));
}

HttpResp handleL1DeleteTodo(const HttpReq& req, EndpointContext& ctx) {
    if (!ctx.assistantStore) return errJson(503, "assistant_store_unavailable", "助手存储未初始化");
    std::string todoId;
    JsonValue body;
    if (parseBodyObject(req, body)) todoId = jStr(body, "todo_id");
    if (todoId.empty()) todoId = queryParam(req.query, "todo_id");
    if (todoId.empty() || !isValidPersonId(todoId)) return errJson(400, "invalid_todo_id", "todo_id 非法");
    TodoItem todo;
    if (!ctx.assistantStore->getTodo(todoId, todo)) return errJson(404, "todo_not_found", "待办不存在");
    todo.deleted = true;
    todo.lastWriter = "laptop";
    TodoItem saved;
    std::string err;
    if (!ctx.assistantStore->upsertLocalTodo(todo, saved, &err)) {
        return errJson(400, err.empty() ? "todo_delete_failed" : err, "待办删除失败");
    }
    if (!ctx.assistantStore->saveAtomic(&err)) return errJson(500, "store_persist_failed", "存储落盘失败");
    auditLog(ctx, "l1_api", "todo_delete", "ok", "todoId=" + saved.todoId);
    return okJson(todoToApiJson(saved));
}

HttpResp handleL1RemoteLock(const HttpReq&, EndpointContext& ctx) {
    const std::string nodeId = ctx.pathParam;
    if (!isValidNodeId(nodeId)) return errJson(400, "invalid_node_id", "节点 ID 非法");
    if (!ctx.wsHub) return errJson(503, "ws_hub_unavailable", "WS 枢纽未启用");
    JsonValue cmd = JsonValue::makeObject();
    cmd.o["type"] = JsonValue::makeString("lock_command");
    cmd.o["action"] = JsonValue::makeString("lock");
    cmd.o["source"] = JsonValue::makeString("l1_api");
    cmd.o["issued_utc_ms"] = JsonValue::makeNumber(static_cast<double>(systemUtcMs()));
    if (!ctx.wsHub->sendEncryptedToNode(nodeId, toJsonString(cmd))) {
        auditLog(ctx, "l1_api", "remote_lock", "node_not_connected", "nodeId=" + nodeId);
        return errJson(404, "node_not_connected", "节点当前未连接");
    }
    auditLog(ctx, "l1_api", "remote_lock", "ok", "nodeId=" + nodeId);
    JsonValue d = JsonValue::makeObject();
    d.o["node_id"] = JsonValue::makeString(nodeId);
    d.o["command"] = JsonValue::makeString("lock");
    d.o["delivered"] = JsonValue::makeBool(true);
    return okJson(std::move(d));
}

void registerAssistantHttpEndpoints(EndpointRegistry& reg) {
    // Admin：Token 签发/吊销、PIN 信封、锁屏策略、节点健康度。
    reg.add({"GET", "/api/v1/assistant/tokens", handleAssistantListTokens, AuthScope::Admin});
    reg.add({"POST", "/api/v1/assistant/tokens", handleAssistantIssueToken, AuthScope::Admin});
    reg.add({"DELETE", "/api/v1/assistant/tokens", handleAssistantRevokeToken, AuthScope::Admin});
    reg.add({"PUT", "/api/v1/assistant/pin", handleAssistantPutPin, AuthScope::Admin});
    reg.add({"GET", "/api/v1/assistant/policy", handleAssistantGetPolicy, AuthScope::Admin});
    reg.add({"PUT", "/api/v1/assistant/policy", handleAssistantPutPolicy, AuthScope::Admin});
    reg.add({"GET", "/api/v1/assistant/nodes", handleAssistantListNodes, AuthScope::Admin});

    // L0 只读感知面。
    reg.add({"GET", "/api/v1/vision/frame", handleL0VisionFrame, AuthScope::L0Read});
    reg.add({"GET", "/api/v1/vision/events", handleL0VisionEvents, AuthScope::L0Read});
    reg.add({"GET", "/api/v1/assistant/feed", handleL0Feed, AuthScope::L0Read});
    reg.add({"GET", "/api/v1/assistant/todos", handleL0ListTodos, AuthScope::L0Read});

    // L1 受限写入面（仅远程上锁，不暴露解锁 / PIN 导出 / PSK 等 L2 能力）。
    reg.add({"POST", "/api/v1/assistant/cards", handleL1CreateCard, AuthScope::L1Write});
    reg.add({"POST", "/api/v1/assistant/todos", handleL1CreateTodo, AuthScope::L1Write});
    reg.add({"PATCH", "/api/v1/assistant/todos", handleL1PatchTodo, AuthScope::L1Write});
    reg.add({"DELETE", "/api/v1/assistant/todos", handleL1DeleteTodo, AuthScope::L1Write});
    reg.add({"POST", "/api/v1/assistant/nodes/{id}/lock", handleL1RemoteLock, AuthScope::L1Write});
}

}  // namespace handlers
}  // namespace vf_service
