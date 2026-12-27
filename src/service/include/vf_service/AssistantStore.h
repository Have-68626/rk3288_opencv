#pragma once

// 助手持久化存储（A2-1）：待办逻辑版本号冲突副本引擎、通用卡片信封、双级 PIN 信封与锁屏策略。
// 全部状态由单一 JSON 文件原子持久化（写 .tmp → 落盘 → 原子替换）。
// 零墙钟：所有版本推进只用逻辑整数 docRev，不读取系统时间。

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include "AssistantCrypto.h"

namespace vf_service {

struct TodoItem {
    std::string todoId;
    std::string title;
    std::string note;
    bool completed = false;
    bool deleted = false;
    std::uint64_t docRev = 0;
    std::string lastWriter;  // laptop | node_a | node_b
    bool isConflictCopy = false;
};

struct FeedCardEnvelope {
    std::string cardId;
    std::string cardType;
    std::string source;
    std::string visibility;  // public_lockscreen | private_unlocked
    int priority = 50;
    std::uint64_t docRev = 0;
    std::int64_t issuedUtcMs = 0;
    int ttlSec = 0;
    std::string title;
    std::string summary;
    std::string payloadJson;
};

// R-05/R-07/R-12：待办 PATCH 补丁；必须区分「字段未提供」与「提供了值」（例如显式清空备注）。
struct TodoPatch {
    bool hasTitle = false;
    std::string title;
    bool hasNote = false;
    std::string note;
    bool hasCompleted = false;
    bool completed = false;
    bool hasDeleted = false;
    bool deleted = false;
};

// R-06：卡片写入调用方身份（来自已认证的 EndpointContext，绝不采信请求体自报）。
struct CardWriteContext {
    bool isAdmin = false;
    bool allowPublicLockscreen = false;
};

struct LockPolicyConfig {
    std::vector<std::string> authorizedUserIds;
    std::vector<std::string> publicLockCardTypes = {"weather", "holiday", "almanac"};
    std::vector<std::string> mirrorWhitelistPackages = {"ph.spacedesk.beta"};
    int autoLockIdleSec = 300;
    double faceLockThreshold = 0.75;
};

// R-05：策略部分更新补丁；单锁内与当前策略合并，避免 handler 跨锁读-改-写覆盖并发提交的其它字段。
struct PolicyPatch {
    bool hasAuthorizedUserIds = false;
    std::vector<std::string> authorizedUserIds;
    bool hasPublicLockCardTypes = false;
    std::vector<std::string> publicLockCardTypes;
    bool hasMirrorWhitelistPackages = false;
    std::vector<std::string> mirrorWhitelistPackages;
    bool hasAutoLockIdleSec = false;
    int autoLockIdleSec = 0;
    bool hasFaceLockThreshold = false;
    double faceLockThreshold = 0.0;
};

class AssistantStore {
public:
    explicit AssistantStore(std::filesystem::path storagePath);

    // 本地新增/编辑待办：新建 docRev=1，编辑 docRev=既有+1；todoId 为空时生成 UUID。
    bool upsertLocalTodo(const TodoItem& todo, TodoItem& savedOut, std::string* errOut = nullptr);

    // 合并远端待办（固定节点优先级 laptop > node_a > node_b）：
    // - 未知 todoId → 直接插入；
    // - baseRev == local.docRev 且 remote.docRev > local.docRev → 无冲突快进；
    // - 并行分叉：胜方留原 todoId 且 docRev = max(local, remote) + 1，败方克隆为
    //   `[冲突副本] ` 新条目写入 conflictCopyOut 并加入存储（无冲突时 conflictCopyOut.todoId 为空）；
    // - 陈旧版本或 base 快照不覆盖本地。
    bool mergeRemoteTodo(const TodoItem& remote, std::uint64_t baseRev, TodoItem& conflictCopyOut,
                         std::string* errOut = nullptr);

    bool getTodo(const std::string& todoId, TodoItem& out) const;
    std::vector<TodoItem> listTodos(bool includeDeleted = false) const;

    // 卡片：visibility 为空时按 private_unlocked 处理；未知 card_type 原样保留。
    bool upsertCard(const FeedCardEnvelope& card, std::string* errOut = nullptr);
    // includePrivate=false 仅返回 visibility == "public_lockscreen" 的卡片（未知可见性视为私有）。
    std::vector<FeedCardEnvelope> listCards(bool includePrivate) const;

    // 双级 PIN 信封：拒绝版本降级（version < 既有 version 时返回 false，errOut="pin_version_downgrade"）。
    bool setRegularPin(const PinKdfEnvelope& env, std::string* errOut = nullptr);
    bool setEmergencyPin(const PinKdfEnvelope& env, std::string* errOut = nullptr);
    bool getRegularPin(PinKdfEnvelope& out) const;
    bool getEmergencyPin(PinKdfEnvelope& out) const;

    LockPolicyConfig getPolicy() const;
    bool setPolicy(const LockPolicyConfig& policy, std::string* errOut = nullptr);

    // ──── R-05/R-06/R-07/R-09/R-12：单锁原子复合写穿接口（handler 使用）────
    // 每个方法在单一 mutex 内完成「校验 → 修改 → saveLocked → 失败还原快照」，
    // 消除 handler 侧跨锁读-改-写与二次 saveAtomic。
    static constexpr std::size_t kMaxStoredTodos = 256;
    static constexpr std::size_t kMaxStoredCards = 256;
    static constexpr std::size_t kMaxTodoTitleBytes = 256;
    static constexpr std::size_t kMaxTodoNoteBytes = 4096;

    // 新建待办：校验非空/长度、todoId 冲突（todo_exists）、总存量配额（todo_quota_exceeded），
    // 固定 lastWriter="laptop"、docRev=1。
    bool createTodoAtomic(const TodoItem& todo, TodoItem& savedOut, std::string* errOut = nullptr);
    // 更新待办：单锁内查存在（todo_not_found）、应用补丁、docRev+1、写穿失败回滚。
    bool patchTodoAtomic(const std::string& todoId, const TodoPatch& patch, TodoItem& savedOut,
                         std::string* errOut = nullptr);
    // 逻辑删除待办：单锁内置 deleted、docRev+1、写穿失败回滚。
    bool deleteTodoAtomic(const std::string& todoId, TodoItem& savedOut, std::string* errOut = nullptr);
    // 策略更新：单锁内校验范围、写穿失败回滚。
    bool setPolicyAtomic(const LockPolicyConfig& policy, std::string* errOut = nullptr);
    // 策略部分更新：单锁内对当前策略应用 has* 字段并校验，写穿失败还原旧策略；savedOut 仅成功时赋值。
    bool patchPolicyAtomic(const PolicyPatch& patch, LockPolicyConfig& savedOut, std::string* errOut = nullptr);
    // 卡片写入：单锁内完成来源/可见性门禁、配额、服务端 doc_rev 计算、写穿失败回滚。
    bool upsertCardAtomic(const FeedCardEnvelope& card, const CardWriteContext& caller,
                          FeedCardEnvelope& savedOut, std::string* errOut = nullptr);
    // PIN 更新：单锁内校验信封与版本严格递增（同版本拒绝，pin_version_downgrade），写穿失败回滚。
    bool setRegularPinAtomic(const PinKdfEnvelope& env, std::string* errOut = nullptr);
    bool setEmergencyPinAtomic(const PinKdfEnvelope& env, std::string* errOut = nullptr);

    bool saveAtomic(std::string* errOut = nullptr);
    bool load(std::string* errOut = nullptr);

    static bool isValidWriter(const std::string& writer);

private:
    bool saveLocked(std::string* errOut) const;

    std::filesystem::path path_;
    mutable std::mutex mu_;
    std::vector<TodoItem> todos_;
    std::vector<FeedCardEnvelope> cards_;
    bool hasRegularPin_ = false;
    PinKdfEnvelope regularPin_;
    bool hasEmergencyPin_ = false;
    PinKdfEnvelope emergencyPin_;
    LockPolicyConfig policy_;
};

}  // namespace vf_service
