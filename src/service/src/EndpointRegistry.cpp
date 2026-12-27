#include "vf_service/EndpointRegistry.h"

#include <cctype>
#include <string>
#include <vector>

namespace vf_service {

namespace {

bool hexNibble(char c, int& out) {
    if (c >= '0' && c <= '9') { out = c - '0'; return true; }
    if (c >= 'a' && c <= 'f') { out = c - 'a' + 10; return true; }
    if (c >= 'A' && c <= 'F') { out = c - 'A' + 10; return true; }
    return false;
}

bool percentDecode(const std::string& raw, std::string& out) {
    out.clear();
    out.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] != '%') {
            out.push_back(raw[i]);
            continue;
        }
        if (i + 2 >= raw.size()) return false;
        int hi = 0, lo = 0;
        if (!hexNibble(raw[i + 1], hi) || !hexNibble(raw[i + 2], lo)) return false;
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
    }
    return true;
}

bool isValidUtf8(const std::string& text) {
    std::size_t i = 0;
    while (i < text.size()) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) { ++i; continue; }
        int extra = 0;
        unsigned int cp = 0;
        if ((c & 0xE0) == 0xC0) { extra = 1; cp = c & 0x1Fu; }
        else if ((c & 0xF0) == 0xE0) { extra = 2; cp = c & 0x0Fu; }
        else if ((c & 0xF8) == 0xF0) { extra = 3; cp = c & 0x07u; }
        else return false;
        if (i + static_cast<std::size_t>(extra) >= text.size()) return false;
        for (int k = 1; k <= extra; ++k) {
            const unsigned char cc = static_cast<unsigned char>(text[i + static_cast<std::size_t>(k)]);
            if ((cc & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (cc & 0x3Fu);
        }
        if (extra == 1 && cp < 0x80) return false;
        if (extra == 2 && cp < 0x800) return false;
        if (extra == 3 && (cp < 0x10000 || cp > 0x10FFFF)) return false;
        if (cp >= 0xD800 && cp <= 0xDFFF) return false;
        i += static_cast<std::size_t>(extra) + 1;
    }
    return true;
}

std::vector<std::string> splitPath(const std::string& path) {
    std::vector<std::string> segments;
    if (path.empty() || path.front() != '/') return segments;
    std::size_t start = 1;
    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        const std::size_t end = slash == std::string::npos ? path.size() : slash;
        segments.push_back(path.substr(start, end - start));
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return segments;
}

enum class TemplateMatch { NoMatch, Match, InvalidParam };

// A1-1（auth-model.md §9）：作用域授权矩阵。
// Anonymous 端点恒放行；WsPskOnly 只由 WS 握手层处理（HTTP 路径一律不放行）；
// Admin 放行全部；L0Read 仅放行 L0Read 端点；L1Write 仅放行 L1Write 端点。
bool scopeAllows(AuthScope required, AuthScope caller) {
    if (required == AuthScope::Anonymous) return true;
    if (required == AuthScope::WsPskOnly) return false;
    if (caller == AuthScope::Admin) return true;
    if (caller == AuthScope::Anonymous) return false;
    if (required == AuthScope::L0Read) return caller == AuthScope::L0Read;
    if (required == AuthScope::L1Write) return caller == AuthScope::L1Write;
    return false;
}

TemplateMatch matchTemplate(const std::string& pattern, const std::string& path, std::string& decoded) {
    const auto patternSegs = splitPath(pattern);
    const auto pathSegs = splitPath(path);
    if (patternSegs.empty() || patternSegs.size() != pathSegs.size()) return TemplateMatch::NoMatch;
    std::string raw;
    bool captured = false;
    for (std::size_t i = 0; i < patternSegs.size(); ++i) {
        if (patternSegs[i] == "{id}") {
            if (captured) return TemplateMatch::NoMatch;  // 仅支持单个参数段
            raw = pathSegs[i];
            captured = true;
            continue;
        }
        if (patternSegs[i] != pathSegs[i]) return TemplateMatch::NoMatch;
    }
    if (!captured) return TemplateMatch::NoMatch;
    if (!percentDecode(raw, decoded)) return TemplateMatch::InvalidParam;
    if (!isValidPersonId(decoded)) return TemplateMatch::InvalidParam;
    return TemplateMatch::Match;
}

}  // namespace

bool isValidPersonId(const std::string& id) {
    if (id.empty() || id.size() > 128) return false;
    if (!isValidUtf8(id)) return false;
    for (const unsigned char c : id) {
        if (c < 0x20 || c == 0x7F) return false;
    }
    if (id.find('/') != std::string::npos || id.find('\\') != std::string::npos) return false;
    if (id.find("..") != std::string::npos) return false;
    return true;
}

void EndpointRegistry::add(EndpointDef def) {
    routes_.push_back(std::move(def));
}

HttpFacesServer::HttpResponse EndpointRegistry::dispatch(const HttpFacesServer::HttpRequest& req,
                                                         EndpointContext& ctx) const {
    bool pathMatched = false;
    // 1) 精确路径优先（避免模板吞掉固定端点）。
    for (const auto& r : routes_) {
        if (r.path == nullptr || std::string(r.path).find('{') != std::string::npos) continue;
        if (req.path == r.path) {
            pathMatched = true;
            if (r.method[0] != '*' && req.method != r.method) continue;
            if (!scopeAllows(r.requiredScope, ctx.callerScope)) {
                return ResponseFactory::err(403, "forbidden", "权限不足");
            }
            ctx.pathParam.clear();
            return r.handler(req, ctx);
        }
    }
    // 2) 参数化模板。
    for (const auto& r : routes_) {
        if (r.path == nullptr || std::string(r.path).find('{') == std::string::npos) continue;
        std::string decoded;
        const TemplateMatch match = matchTemplate(r.path, req.path, decoded);
        if (match == TemplateMatch::NoMatch) continue;
        pathMatched = true;
        if (r.method[0] != '*' && req.method != r.method) continue;
        if (!scopeAllows(r.requiredScope, ctx.callerScope)) {
            return ResponseFactory::err(403, "forbidden", "权限不足");
        }
        if (match == TemplateMatch::InvalidParam) {
            return ResponseFactory::err(400, "invalid_person_id", "人员 ID 非法");
        }
        ctx.pathParam = std::move(decoded);
        return r.handler(req, ctx);
    }
    if (pathMatched) {
        return ResponseFactory::err(405, "method_not_allowed", "不支持的请求方法");
    }
    return ResponseFactory::err(404, "not_found", "未知端点");
}

namespace ResponseFactory {

HttpFacesServer::HttpResponse ok(const std::string& jsonBody) {
    HttpFacesServer::HttpResponse resp;
    resp.status = 200;
    resp.reason = "OK";
    resp.contentType = "application/json; charset=utf-8";
    resp.body = jsonBody.empty() ? "{}" : jsonBody;
    resp.close = true;
    return resp;
}

HttpFacesServer::HttpResponse err(int code, const std::string& msg, const std::string& details) {
    HttpFacesServer::HttpResponse resp;
    resp.status = code;
    resp.reason = (code == 404 ? "Not Found" : code == 405 ? "Method Not Allowed" : code == 403 ? "Forbidden" : "Error");
    resp.contentType = "application/json; charset=utf-8";
    resp.body = "{\"error\":\"" + msg + "\",\"details\":\"" + details + "\"}";
    resp.close = true;
    return resp;
}

}  // namespace ResponseFactory
}  // namespace vf_service
