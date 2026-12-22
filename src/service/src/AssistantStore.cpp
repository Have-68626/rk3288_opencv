#include "vf_service/AssistantStore.h"

#include "vf_service/JsonLite.h"
#include "vf_service/Platform.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <sstream>
#include <system_error>
#include <utility>

namespace vf_service {
namespace {

constexpr int kStoreFormatVersion = 1;
constexpr const char* kConflictCopyPrefix = "[冲突副本] ";

void setErr(std::string* errOut, const std::string& msg) {
    if (errOut) *errOut = msg;
}

int writerRank(const std::string& writer) {
    if (writer == "laptop") return 0;
    if (writer == "node_a") return 1;
    if (writer == "node_b") return 2;
    return 99;
}

std::string bytesToHex(const std::vector<std::uint8_t>& bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (std::uint8_t b : bytes) {
        out.push_back(kHex[(b >> 4) & 0x0F]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

std::string generateUuidV4() {
    std::vector<std::uint8_t> rnd;
    std::string err;
    if (!randomBytes(16, rnd, err) || rnd.size() != 16) {
        return {};
    }
    rnd[6] = static_cast<std::uint8_t>((rnd[6] & 0x0F) | 0x40);
    rnd[8] = static_cast<std::uint8_t>((rnd[8] & 0x3F) | 0x80);
    const std::string hex = bytesToHex(rnd);
    return hex.substr(0, 8) + "-" + hex.substr(8, 4) + "-" + hex.substr(12, 4) + "-" + hex.substr(16, 4) + "-" +
           hex.substr(20, 12);
}

bool sameTodoContent(const TodoItem& a, const TodoItem& b) {
    return a.title == b.title && a.note == b.note && a.completed == b.completed && a.deleted == b.deleted &&
           a.isConflictCopy == b.isConflictCopy;
}

std::string withConflictPrefix(const std::string& title) {
    if (title.rfind(kConflictCopyPrefix, 0) == 0) return title;
    return std::string(kConflictCopyPrefix) + title;
}

JsonValue todoToJson(const TodoItem& t) {
    JsonValue o = JsonValue::makeObject();
    o.o["todoId"] = JsonValue::makeString(t.todoId);
    o.o["title"] = JsonValue::makeString(t.title);
    o.o["note"] = JsonValue::makeString(t.note);
    o.o["completed"] = JsonValue::makeBool(t.completed);
    o.o["deleted"] = JsonValue::makeBool(t.deleted);
    o.o["docRev"] = JsonValue::makeNumber(static_cast<double>(t.docRev));
    o.o["lastWriter"] = JsonValue::makeString(t.lastWriter);
    o.o["isConflictCopy"] = JsonValue::makeBool(t.isConflictCopy);
    return o;
}

TodoItem todoFromJson(const JsonValue& o) {
    TodoItem t;
    auto str = [&](const char* key) -> std::string {
        const JsonValue* v = o.find(key);
        return (v && v->isString()) ? v->s : std::string();
    };
    auto boolean = [&](const char* key) -> bool {
        const JsonValue* v = o.find(key);
        return (v && v->isBool()) ? v->b : false;
    };
    auto number = [&](const char* key) -> double {
        const JsonValue* v = o.find(key);
        return (v && v->isNumber()) ? v->n : 0.0;
    };
    t.todoId = str("todoId");
    t.title = str("title");
    t.note = str("note");
    t.completed = boolean("completed");
    t.deleted = boolean("deleted");
    t.docRev = static_cast<std::uint64_t>(std::llround(std::max(0.0, number("docRev"))));
    t.lastWriter = str("lastWriter");
    t.isConflictCopy = boolean("isConflictCopy");
    return t;
}

JsonValue cardToJson(const FeedCardEnvelope& c) {
    JsonValue o = JsonValue::makeObject();
    o.o["cardId"] = JsonValue::makeString(c.cardId);
    o.o["cardType"] = JsonValue::makeString(c.cardType);
    o.o["source"] = JsonValue::makeString(c.source);
    o.o["visibility"] = JsonValue::makeString(c.visibility);
    o.o["priority"] = JsonValue::makeNumber(static_cast<double>(c.priority));
    o.o["docRev"] = JsonValue::makeNumber(static_cast<double>(c.docRev));
    o.o["issuedUtcMs"] = JsonValue::makeNumber(static_cast<double>(c.issuedUtcMs));
    o.o["ttlSec"] = JsonValue::makeNumber(static_cast<double>(c.ttlSec));
    o.o["title"] = JsonValue::makeString(c.title);
    o.o["summary"] = JsonValue::makeString(c.summary);
    o.o["payloadJson"] = JsonValue::makeString(c.payloadJson);
    return o;
}

FeedCardEnvelope cardFromJson(const JsonValue& o) {
    FeedCardEnvelope c;
    auto str = [&](const char* key) -> std::string {
        const JsonValue* v = o.find(key);
        return (v && v->isString()) ? v->s : std::string();
    };
    auto number = [&](const char* key) -> double {
        const JsonValue* v = o.find(key);
        return (v && v->isNumber()) ? v->n : 0.0;
    };
    c.cardId = str("cardId");
    c.cardType = str("cardType");
    c.source = str("source");
    c.visibility = str("visibility");
    c.priority = static_cast<int>(std::llround(number("priority")));
    c.docRev = static_cast<std::uint64_t>(std::llround(std::max(0.0, number("docRev"))));
    c.issuedUtcMs = static_cast<std::int64_t>(std::llround(number("issuedUtcMs")));
    c.ttlSec = static_cast<int>(std::llround(number("ttlSec")));
    c.title = str("title");
    c.summary = str("summary");
    c.payloadJson = str("payloadJson");
    return c;
}

JsonValue pinToJson(const PinKdfEnvelope& e) {
    JsonValue o = JsonValue::makeObject();
    o.o["version"] = JsonValue::makeNumber(static_cast<double>(e.version));
    o.o["kdf"] = JsonValue::makeString(e.kdf);
    o.o["iterations"] = JsonValue::makeNumber(static_cast<double>(e.iterations));
    o.o["saltB64"] = JsonValue::makeString(e.saltB64);
    o.o["hashB64"] = JsonValue::makeString(e.hashB64);
    o.o["isEmergency"] = JsonValue::makeBool(e.isEmergency);
    return o;
}

bool pinFromJson(const JsonValue& o, PinKdfEnvelope& out) {
    if (!o.isObject()) return false;
    const JsonValue* version = o.find("version");
    const JsonValue* kdf = o.find("kdf");
    const JsonValue* iterations = o.find("iterations");
    const JsonValue* salt = o.find("saltB64");
    const JsonValue* hash = o.find("hashB64");
    if (!version || !version->isNumber() || !kdf || !kdf->isString() || !iterations || !iterations->isNumber() ||
        !salt || !salt->isString() || !hash || !hash->isString()) {
        return false;
    }
    PinKdfEnvelope e;
    e.version = static_cast<std::uint64_t>(std::llround(std::max(0.0, version->n)));
    e.kdf = kdf->s;
    e.iterations = static_cast<std::uint32_t>(std::llround(std::max(0.0, iterations->n)));
    e.saltB64 = salt->s;
    e.hashB64 = hash->s;
    const JsonValue* emergency = o.find("isEmergency");
    e.isEmergency = (emergency && emergency->isBool()) ? emergency->b : false;
    out = std::move(e);
    return true;
}

JsonValue stringArrayToJson(const std::vector<std::string>& items) {
    JsonValue arr = JsonValue::makeArray();
    for (const auto& s : items) arr.a.push_back(JsonValue::makeString(s));
    return arr;
}

std::vector<std::string> stringArrayFromJson(const JsonValue* v) {
    std::vector<std::string> out;
    if (!v || !v->isArray()) return out;
    for (const auto& item : v->a) {
        if (item.isString()) out.push_back(item.s);
    }
    return out;
}

JsonValue policyToJson(const LockPolicyConfig& p) {
    JsonValue o = JsonValue::makeObject();
    o.o["authorizedUserIds"] = stringArrayToJson(p.authorizedUserIds);
    o.o["publicLockCardTypes"] = stringArrayToJson(p.publicLockCardTypes);
    o.o["mirrorWhitelistPackages"] = stringArrayToJson(p.mirrorWhitelistPackages);
    o.o["autoLockIdleSec"] = JsonValue::makeNumber(static_cast<double>(p.autoLockIdleSec));
    o.o["faceLockThreshold"] = JsonValue::makeNumber(p.faceLockThreshold);
    return o;
}

LockPolicyConfig policyFromJson(const JsonValue& o) {
    LockPolicyConfig p;  // 保持默认值，缺字段时回退默认
    if (!o.isObject()) return p;
    if (const JsonValue* v = o.find("authorizedUserIds")) p.authorizedUserIds = stringArrayFromJson(v);
    if (const JsonValue* v = o.find("publicLockCardTypes")) p.publicLockCardTypes = stringArrayFromJson(v);
    if (const JsonValue* v = o.find("mirrorWhitelistPackages")) p.mirrorWhitelistPackages = stringArrayFromJson(v);
    if (const JsonValue* v = o.find("autoLockIdleSec"); v && v->isNumber()) {
        p.autoLockIdleSec = static_cast<int>(std::llround(v->n));
    }
    if (const JsonValue* v = o.find("faceLockThreshold"); v && v->isNumber()) p.faceLockThreshold = v->n;
    return p;
}

bool isValidPinEnvelope(const PinKdfEnvelope& env, std::string* errOut) {
    if (env.kdf != "pbkdf2-hmac-sha256") {
        setErr(errOut, "unsupported_kdf");
        return false;
    }
    if (env.iterations < kMinPinPbkdf2Iterations) {
        setErr(errOut, "iterations_below_minimum");
        return false;
    }
    if (env.iterations > kMaxPinPbkdf2Iterations) {
        setErr(errOut, "iterations_above_maximum");
        return false;
    }
    if (env.saltB64.empty() || env.hashB64.empty()) {
        setErr(errOut, "invalid_pin_envelope");
        return false;
    }
    // R-13：信封内容也必须在写库前可解码且摘要为固定 32 字节 SHA-256。
    CryptoBytes salt;
    CryptoBytes hash;
    if (!base64Decode(env.saltB64, salt) || !base64Decode(env.hashB64, hash) || salt.empty() ||
        hash.size() != 32) {
        setErr(errOut, "invalid_pin_envelope");
        return false;
    }
    return true;
}

bool isValidPolicy(const LockPolicyConfig& policy, std::string* errOut) {
    if (policy.autoLockIdleSec < 0 || policy.autoLockIdleSec > 86400) {
        setErr(errOut, "invalid_auto_lock_idle_sec");
        return false;
    }
    if (!std::isfinite(policy.faceLockThreshold) || policy.faceLockThreshold < 0.0 || policy.faceLockThreshold > 1.0) {
        setErr(errOut, "invalid_face_lock_threshold");
        return false;
    }
    return true;
}

}  // namespace

AssistantStore::AssistantStore(std::filesystem::path storagePath) : path_(std::move(storagePath)) {}

bool AssistantStore::isValidWriter(const std::string& writer) {
    return writerRank(writer) < 99;
}

bool AssistantStore::upsertLocalTodo(const TodoItem& todo, TodoItem& savedOut, std::string* errOut) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!isValidWriter(todo.lastWriter)) {
        setErr(errOut, "invalid_writer");
        return false;
    }
    TodoItem saved = todo;
    if (saved.todoId.empty()) {
        saved.todoId = generateUuidV4();
        if (saved.todoId.empty()) {
            setErr(errOut, "uuid_generation_failed");
            return false;
        }
    }
    for (auto& existing : todos_) {
        if (existing.todoId == saved.todoId) {
            saved.docRev = existing.docRev + 1;
            existing = saved;
            savedOut = saved;
            if (errOut) errOut->clear();
            return true;
        }
    }
    saved.docRev = 1;
    todos_.push_back(saved);
    savedOut = saved;
    if (errOut) errOut->clear();
    return true;
}

bool AssistantStore::mergeRemoteTodo(const TodoItem& remote, std::uint64_t baseRev, TodoItem& conflictCopyOut,
                                     std::string* errOut) {
    std::lock_guard<std::mutex> lock(mu_);
    conflictCopyOut = TodoItem{};
    if (remote.todoId.empty()) {
        setErr(errOut, "empty_todo_id");
        return false;
    }
    if (!isValidWriter(remote.lastWriter)) {
        setErr(errOut, "invalid_writer");
        return false;
    }
    if (remote.docRev == 0) {
        setErr(errOut, "invalid_doc_rev");
        return false;
    }

    auto it = std::find_if(todos_.begin(), todos_.end(),
                           [&](const TodoItem& t) { return t.todoId == remote.todoId; });
    if (it == todos_.end()) {
        todos_.push_back(remote);
        if (errOut) errOut->clear();
        return true;
    }

    const TodoItem local = *it;
    if (remote.docRev == local.docRev && sameTodoContent(remote, local)) {
        if (errOut) errOut->clear();
        return true;  // 幂等重放
    }
    // 无冲突快进：远端基于本地当前版本前进。
    if (baseRev == local.docRev && remote.docRev > local.docRev) {
        *it = remote;
        if (errOut) errOut->clear();
        return true;
    }
    // 陈旧版本或 base 快照（非编辑）不覆盖本地。
    if (remote.docRev <= local.docRev && remote.docRev <= baseRev) {
        if (errOut) errOut->clear();
        return true;
    }

    // 并行分叉：固定节点序 laptop > node_a > node_b（同节点时较新 docRev 胜出，再同则保留本地）。
    const int localRank = writerRank(local.lastWriter);
    const int remoteRank = writerRank(remote.lastWriter);
    bool remoteWins = remoteRank < localRank;
    if (remoteRank == localRank) remoteWins = remote.docRev > local.docRev;

    const TodoItem winner = remoteWins ? remote : local;
    const TodoItem loser = remoteWins ? local : remote;

    TodoItem effective = winner;
    effective.docRev = std::max(local.docRev, remote.docRev) + 1;
    *it = effective;

    TodoItem clone = loser;
    clone.todoId = generateUuidV4();
    if (clone.todoId.empty()) {
        setErr(errOut, "uuid_generation_failed");
        return false;
    }
    clone.title = withConflictPrefix(clone.title);
    clone.isConflictCopy = true;
    clone.docRev = 1;
    todos_.push_back(clone);
    conflictCopyOut = clone;
    if (errOut) errOut->clear();
    return true;
}

bool AssistantStore::getTodo(const std::string& todoId, TodoItem& out) const {
    std::lock_guard<std::mutex> lock(mu_);
    for (const auto& t : todos_) {
        if (t.todoId == todoId) {
            out = t;
            return true;
        }
    }
    return false;
}

std::vector<TodoItem> AssistantStore::listTodos(bool includeDeleted) const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<TodoItem> out;
    out.reserve(todos_.size());
    for (const auto& t : todos_) {
        if (!includeDeleted && t.deleted) continue;
        out.push_back(t);
    }
    return out;
}

bool AssistantStore::upsertCard(const FeedCardEnvelope& card, std::string* errOut) {
    std::lock_guard<std::mutex> lock(mu_);
    if (card.cardId.empty()) {
        setErr(errOut, "empty_card_id");
        return false;
    }
    FeedCardEnvelope stored = card;
    if (stored.visibility.empty()) stored.visibility = "private_unlocked";
    for (auto& existing : cards_) {
        if (existing.cardId == stored.cardId) {
            if (stored.docRev < existing.docRev) {
                setErr(errOut, "stale_doc_rev");
                return false;
            }
            existing = stored;
            if (errOut) errOut->clear();
            return true;
        }
    }
    cards_.push_back(stored);
    if (errOut) errOut->clear();
    return true;
}

std::vector<FeedCardEnvelope> AssistantStore::listCards(bool includePrivate) const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<FeedCardEnvelope> out;
    for (const auto& c : cards_) {
        if (!includePrivate && c.visibility != "public_lockscreen") continue;
        out.push_back(c);
    }
    return out;
}

bool AssistantStore::setRegularPin(const PinKdfEnvelope& env, std::string* errOut) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!isValidPinEnvelope(env, errOut)) return false;
    if (hasRegularPin_ && env.version <= regularPin_.version) {
        setErr(errOut, "pin_version_downgrade");
        return false;
    }
    regularPin_ = env;
    regularPin_.isEmergency = false;
    hasRegularPin_ = true;
    if (errOut) errOut->clear();
    return true;
}

bool AssistantStore::setEmergencyPin(const PinKdfEnvelope& env, std::string* errOut) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!isValidPinEnvelope(env, errOut)) return false;
    if (hasEmergencyPin_ && env.version <= emergencyPin_.version) {
        setErr(errOut, "pin_version_downgrade");
        return false;
    }
    emergencyPin_ = env;
    emergencyPin_.isEmergency = true;
    hasEmergencyPin_ = true;
    if (errOut) errOut->clear();
    return true;
}

bool AssistantStore::getRegularPin(PinKdfEnvelope& out) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (!hasRegularPin_) return false;
    out = regularPin_;
    return true;
}

bool AssistantStore::getEmergencyPin(PinKdfEnvelope& out) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (!hasEmergencyPin_) return false;
    out = emergencyPin_;
    return true;
}

LockPolicyConfig AssistantStore::getPolicy() const {
    std::lock_guard<std::mutex> lock(mu_);
    return policy_;
}

bool AssistantStore::setPolicy(const LockPolicyConfig& policy, std::string* errOut) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!isValidPolicy(policy, errOut)) return false;
    policy_ = policy;
    if (errOut) errOut->clear();
    return true;
}

bool AssistantStore::saveAtomic(std::string* errOut) {
    std::lock_guard<std::mutex> lock(mu_);
    return saveLocked(errOut);
}

// R-05/R-06/R-07/R-09/R-12：单锁原子复合写穿接口。
// 每个方法在单一 mutex 内完成「校验 → 修改 → saveLocked」，任一步失败都还原修改前的内存状态，
// 避免 handler 侧跨锁读-改-写导致丢更新，或先改内存再落盘失败导致内存/磁盘不一致。
bool AssistantStore::createTodoAtomic(const TodoItem& todo, TodoItem& savedOut, std::string* errOut) {
    std::lock_guard<std::mutex> lock(mu_);
    if (todo.title.empty()) {
        setErr(errOut, "missing_title");
        return false;
    }
    if (todo.title.size() > kMaxTodoTitleBytes) {
        setErr(errOut, "title_too_long");
        return false;
    }
    if (todo.note.size() > kMaxTodoNoteBytes) {
        setErr(errOut, "note_too_long");
        return false;
    }
    TodoItem saved = todo;
    if (saved.todoId.empty()) {
        saved.todoId = generateUuidV4();
        if (saved.todoId.empty()) {
            setErr(errOut, "uuid_generation_failed");
            return false;
        }
    } else {
        for (const auto& existing : todos_) {
            if (existing.todoId == saved.todoId) {
                setErr(errOut, "todo_exists");
                return false;
            }
        }
    }
    // 配额按全部存量（含逻辑删除墓碑，待办保留冲突与同步历史）统计。
    if (todos_.size() >= kMaxStoredTodos) {
        setErr(errOut, "todo_quota_exceeded");
        return false;
    }
    saved.docRev = 1;
    saved.lastWriter = "laptop";
    todos_.push_back(saved);
    if (!saveLocked(errOut)) {
        todos_.pop_back();
        return false;
    }
    savedOut = saved;
    if (errOut) errOut->clear();
    return true;
}

bool AssistantStore::patchTodoAtomic(const std::string& todoId, const TodoPatch& patch, TodoItem& savedOut,
                                     std::string* errOut) {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = std::find_if(todos_.begin(), todos_.end(),
                           [&](const TodoItem& t) { return t.todoId == todoId; });
    if (it == todos_.end()) {
        setErr(errOut, "todo_not_found");
        return false;
    }
    const TodoItem previous = *it;
    TodoItem updated = previous;
    if (patch.hasTitle) {
        if (patch.title.empty()) {
            setErr(errOut, "missing_title");
            return false;
        }
        updated.title = patch.title;
    }
    if (patch.hasNote) updated.note = patch.note;
    if (patch.hasCompleted) updated.completed = patch.completed;
    if (patch.hasDeleted) updated.deleted = patch.deleted;
    if (updated.title.size() > kMaxTodoTitleBytes) {
        setErr(errOut, "title_too_long");
        return false;
    }
    if (updated.note.size() > kMaxTodoNoteBytes) {
        setErr(errOut, "note_too_long");
        return false;
    }
    updated.docRev = previous.docRev + 1;
    updated.lastWriter = "laptop";
    *it = updated;
    if (!saveLocked(errOut)) {
        *it = previous;
        return false;
    }
    savedOut = updated;
    if (errOut) errOut->clear();
    return true;
}

bool AssistantStore::deleteTodoAtomic(const std::string& todoId, TodoItem& savedOut, std::string* errOut) {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = std::find_if(todos_.begin(), todos_.end(),
                           [&](const TodoItem& t) { return t.todoId == todoId; });
    if (it == todos_.end()) {
        setErr(errOut, "todo_not_found");
        return false;
    }
    const TodoItem previous = *it;
    TodoItem updated = previous;
    updated.deleted = true;
    updated.docRev = previous.docRev + 1;
    updated.lastWriter = "laptop";
    *it = updated;
    if (!saveLocked(errOut)) {
        *it = previous;
        return false;
    }
    savedOut = updated;
    if (errOut) errOut->clear();
    return true;
}

bool AssistantStore::setPolicyAtomic(const LockPolicyConfig& policy, std::string* errOut) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!isValidPolicy(policy, errOut)) return false;
    const LockPolicyConfig previous = policy_;
    policy_ = policy;
    if (!saveLocked(errOut)) {
        policy_ = previous;
        return false;
    }
    if (errOut) errOut->clear();
    return true;
}

bool AssistantStore::patchPolicyAtomic(const PolicyPatch& patch, LockPolicyConfig& savedOut,
                                       std::string* errOut) {
    std::lock_guard<std::mutex> lock(mu_);
    const LockPolicyConfig previous = policy_;
    LockPolicyConfig merged = previous;
    if (patch.hasAuthorizedUserIds) merged.authorizedUserIds = patch.authorizedUserIds;
    if (patch.hasPublicLockCardTypes) merged.publicLockCardTypes = patch.publicLockCardTypes;
    if (patch.hasMirrorWhitelistPackages) merged.mirrorWhitelistPackages = patch.mirrorWhitelistPackages;
    if (patch.hasAutoLockIdleSec) merged.autoLockIdleSec = patch.autoLockIdleSec;
    if (patch.hasFaceLockThreshold) merged.faceLockThreshold = patch.faceLockThreshold;
    if (!isValidPolicy(merged, errOut)) return false;
    policy_ = merged;
    if (!saveLocked(errOut)) {
        policy_ = previous;
        return false;
    }
    savedOut = merged;
    if (errOut) errOut->clear();
    return true;
}

bool AssistantStore::upsertCardAtomic(const FeedCardEnvelope& card, const CardWriteContext& caller,
                                      FeedCardEnvelope& savedOut, std::string* errOut) {
    std::lock_guard<std::mutex> lock(mu_);
    if (card.cardId.empty()) {
        setErr(errOut, "empty_card_id");
        return false;
    }
    if (card.source.empty()) {
        setErr(errOut, "missing_source");
        return false;
    }
    // R-06：builtin. 是服务器内置来源命名空间，非 Admin 调用方不得自报（防伪造内置卡片）。
    if (!caller.isAdmin && card.source.rfind("builtin.", 0) == 0) {
        setErr(errOut, "forbidden_source");
        return false;
    }
    FeedCardEnvelope stored = card;
    if (stored.visibility.empty()) stored.visibility = "private_unlocked";
    if (stored.visibility != "private_unlocked" && stored.visibility != "public_lockscreen") {
        setErr(errOut, "invalid_visibility");
        return false;
    }
    if (stored.visibility == "public_lockscreen") {
        // L1 需显式能力位；Admin 放行能力位但仍受 card_type 白名单约束。
        if (!caller.isAdmin && !caller.allowPublicLockscreen) {
            setErr(errOut, "public_capability_required");
            return false;
        }
        const bool typeAllowed = std::find(policy_.publicLockCardTypes.begin(), policy_.publicLockCardTypes.end(),
                                           stored.cardType) != policy_.publicLockCardTypes.end();
        if (!typeAllowed) {
            setErr(errOut, "public_visibility_not_allowed");
            return false;
        }
    }
    // R-12：doc_rev 忽略客户端输入，统一由服务端在锁内计算（新建 1，更新 existing+1），
    // 因而不会出现客户端任意跳版本或 stale 覆盖。
    const std::size_t missing = cards_.size();
    std::size_t existingIdx = missing;
    for (std::size_t i = 0; i < cards_.size(); ++i) {
        if (cards_[i].cardId == stored.cardId) {
            existingIdx = i;
            break;
        }
    }
    if (existingIdx != missing) {
        stored.docRev = cards_[existingIdx].docRev + 1;
        const FeedCardEnvelope previous = cards_[existingIdx];
        cards_[existingIdx] = stored;
        if (!saveLocked(errOut)) {
            cards_[existingIdx] = previous;
            return false;
        }
    } else {
        if (cards_.size() >= kMaxStoredCards) {
            setErr(errOut, "card_quota_exceeded");
            return false;
        }
        stored.docRev = 1;
        cards_.push_back(stored);
        if (!saveLocked(errOut)) {
            cards_.pop_back();
            return false;
        }
    }
    savedOut = stored;
    if (errOut) errOut->clear();
    return true;
}

bool AssistantStore::setRegularPinAtomic(const PinKdfEnvelope& env, std::string* errOut) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!isValidPinEnvelope(env, errOut)) return false;
    if (hasRegularPin_ && env.version <= regularPin_.version) {
        setErr(errOut, "pin_version_downgrade");
        return false;
    }
    PinKdfEnvelope stored = env;
    stored.isEmergency = false;
    const bool hadPrevious = hasRegularPin_;
    const PinKdfEnvelope previous = regularPin_;
    regularPin_ = stored;
    hasRegularPin_ = true;
    if (!saveLocked(errOut)) {
        regularPin_ = previous;
        hasRegularPin_ = hadPrevious;
        return false;
    }
    if (errOut) errOut->clear();
    return true;
}

bool AssistantStore::setEmergencyPinAtomic(const PinKdfEnvelope& env, std::string* errOut) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!isValidPinEnvelope(env, errOut)) return false;
    if (hasEmergencyPin_ && env.version <= emergencyPin_.version) {
        setErr(errOut, "pin_version_downgrade");
        return false;
    }
    PinKdfEnvelope stored = env;
    stored.isEmergency = true;
    const bool hadPrevious = hasEmergencyPin_;
    const PinKdfEnvelope previous = emergencyPin_;
    emergencyPin_ = stored;
    hasEmergencyPin_ = true;
    if (!saveLocked(errOut)) {
        emergencyPin_ = previous;
        hasEmergencyPin_ = hadPrevious;
        return false;
    }
    if (errOut) errOut->clear();
    return true;
}

bool AssistantStore::saveLocked(std::string* errOut) const {
    if (path_.empty()) {
        setErr(errOut, "no_storage_path");
        return false;
    }
    JsonValue root = JsonValue::makeObject();
    root.o["version"] = JsonValue::makeNumber(kStoreFormatVersion);

    JsonValue todos = JsonValue::makeArray();
    for (const auto& t : todos_) todos.a.push_back(todoToJson(t));
    root.o["todos"] = std::move(todos);

    JsonValue cards = JsonValue::makeArray();
    for (const auto& c : cards_) cards.a.push_back(cardToJson(c));
    root.o["cards"] = std::move(cards);

    JsonValue pins = JsonValue::makeObject();
    if (hasRegularPin_) pins.o["regular"] = pinToJson(regularPin_);
    if (hasEmergencyPin_) pins.o["emergency"] = pinToJson(emergencyPin_);
    root.o["pins"] = std::move(pins);

    root.o["policy"] = policyToJson(policy_);

    const std::string content = toJsonString(root, true) + "\n";

    std::error_code ec;
    const std::filesystem::path parent = path_.parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);

    std::filesystem::path tmp = path_;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            setErr(errOut, "write_failed");
            return false;
        }
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.flush();
        if (!out.good()) {
            setErr(errOut, "write_failed");
            return false;
        }
    }
    std::string permErr;
    if (!platform::restrictFileOwnerOnly(tmp, permErr)) {
        std::filesystem::remove(tmp, ec);
        setErr(errOut, "restrict_permissions_failed");
        return false;
    }
    if (!platform::replaceFileWriteThrough(tmp, path_, permErr)) {
        std::filesystem::remove(tmp, ec);
        setErr(errOut, "rename_failed");
        return false;
    }
    if (errOut) errOut->clear();
    return true;
}

bool AssistantStore::load(std::string* errOut) {
    std::lock_guard<std::mutex> lock(mu_);
    std::error_code ec;
    if (!std::filesystem::exists(path_, ec)) {
        todos_.clear();
        cards_.clear();
        hasRegularPin_ = false;
        regularPin_ = PinKdfEnvelope{};
        hasEmergencyPin_ = false;
        emergencyPin_ = PinKdfEnvelope{};
        policy_ = LockPolicyConfig{};
        if (errOut) errOut->clear();
        return true;  // 尚无落盘文件 = 空存储（默认策略）
    }
    std::ifstream in(path_, std::ios::binary);
    if (!in) {
        setErr(errOut, "open_failed");
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();

    JsonValue root;
    std::string parseErr;
    if (!parseJson(text, root, parseErr) || !root.isObject()) {
        setErr(errOut, "parse_failed");
        return false;
    }
    const JsonValue* version = root.find("version");
    if (!version || !version->isNumber() ||
        static_cast<int>(std::llround(version->n)) != kStoreFormatVersion) {
        setErr(errOut, "unsupported_version");
        return false;
    }

    std::vector<TodoItem> todos;
    if (const JsonValue* arr = root.find("todos")) {
        if (!arr->isArray()) {
            setErr(errOut, "malformed_todos");
            return false;
        }
        for (const auto& item : arr->a) {
            if (!item.isObject()) {
                setErr(errOut, "malformed_todos");
                return false;
            }
            todos.push_back(todoFromJson(item));
        }
    }

    std::vector<FeedCardEnvelope> cards;
    if (const JsonValue* arr = root.find("cards")) {
        if (!arr->isArray()) {
            setErr(errOut, "malformed_cards");
            return false;
        }
        for (const auto& item : arr->a) {
            if (!item.isObject()) {
                setErr(errOut, "malformed_cards");
                return false;
            }
            cards.push_back(cardFromJson(item));
        }
    }

    bool hasRegular = false;
    PinKdfEnvelope regular;
    bool hasEmergency = false;
    PinKdfEnvelope emergency;
    if (const JsonValue* pins = root.find("pins")) {
        if (!pins->isObject()) {
            setErr(errOut, "malformed_pins");
            return false;
        }
        if (const JsonValue* reg = pins->find("regular")) {
            if (!pinFromJson(*reg, regular)) {
                setErr(errOut, "malformed_pins");
                return false;
            }
            regular.isEmergency = false;
            hasRegular = true;
        }
        if (const JsonValue* emg = pins->find("emergency")) {
            if (!pinFromJson(*emg, emergency)) {
                setErr(errOut, "malformed_pins");
                return false;
            }
            emergency.isEmergency = true;
            hasEmergency = true;
        }
    }

    LockPolicyConfig policy;
    if (const JsonValue* p = root.find("policy")) policy = policyFromJson(*p);

    todos_ = std::move(todos);
    cards_ = std::move(cards);
    hasRegularPin_ = hasRegular;
    regularPin_ = std::move(regular);
    hasEmergencyPin_ = hasEmergency;
    emergencyPin_ = std::move(emergency);
    policy_ = std::move(policy);
    if (errOut) errOut->clear();
    return true;
}

}  // namespace vf_service
