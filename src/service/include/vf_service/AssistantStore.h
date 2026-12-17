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

struct LockPolicyConfig {
    std::vector<std::string> authorizedUserIds;
    std::vector<std::string> publicLockCardTypes = {"weather", "holiday", "almanac"};
    std::vector<std::string> mirrorWhitelistPackages = {"ph.spacedesk.beta"};
    int autoLockIdleSec = 300;
    double faceLockThreshold = 0.75;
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
