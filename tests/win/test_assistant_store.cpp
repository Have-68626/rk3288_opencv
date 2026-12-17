// A2-1：待办逻辑版本号冲突副本引擎与通用卡片持久化存储。
// 合并语义（设计规格 §5.3）：
// - 无冲突快进：remote.baseRev == local.docRev 且 remote.docRev > local.docRev → 直接覆盖；
// - 并行冲突：固定节点序 laptop > node_a > node_b，胜方保留原 todoId 且 docRev = max + 1，
//   败方克隆为 `[冲突副本] ` 新条目；陈旧版本不覆盖本地。

#include "vf_service/AssistantStore.h"
#include "vf_service/AssistantCrypto.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace vf_service;

namespace {

std::filesystem::path makeTestStorePath(const std::wstring& name) {
    const auto base = std::filesystem::temp_directory_path() / L"rk3288_opencv_assistant_store_tests" / name;
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    std::filesystem::create_directories(base, ec);
    return base / L"assistant_store.json";
}

std::string readFileText(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool containsString(const std::vector<std::string>& list, const std::string& value) {
    return std::find(list.begin(), list.end(), value) != list.end();
}

const TodoItem* findTodo(const std::vector<TodoItem>& todos, const std::string& id) {
    for (const auto& t : todos) {
        if (t.todoId == id) return &t;
    }
    return nullptr;
}

}  // namespace

// 无冲突快进：remote.baseRev == local.docRev 且 remote.docRev > local.docRev 直接覆盖，不产生冲突副本；
// 陈旧版本与 base 快照不覆盖本地。
TEST(AssistantStore, MergeFastForwardUpdatesWithoutConflictCopy) {
    const auto path = makeTestStorePath(L"fast_forward");
    AssistantStore store(path);
    std::string err;

    TodoItem local;
    local.todoId = "todo-ff";
    local.title = "v1";
    local.note = "note-v1";
    local.lastWriter = "laptop";
    TodoItem saved;
    ASSERT_TRUE(store.upsertLocalTodo(local, saved, &err)) << err;
    EXPECT_EQ(saved.docRev, 1u);
    EXPECT_FALSE(saved.isConflictCopy);

    TodoItem remote = saved;
    remote.title = "v2 from node_a";
    remote.completed = true;
    remote.docRev = 2;
    remote.lastWriter = "node_a";
    TodoItem conflict;
    ASSERT_TRUE(store.mergeRemoteTodo(remote, saved.docRev, conflict, &err)) << err;
    EXPECT_TRUE(conflict.todoId.empty());

    TodoItem got;
    ASSERT_TRUE(store.getTodo("todo-ff", got));
    EXPECT_EQ(got.title, "v2 from node_a");
    EXPECT_EQ(got.note, "note-v1");
    EXPECT_TRUE(got.completed);
    EXPECT_EQ(got.docRev, 2u);
    EXPECT_EQ(got.lastWriter, "node_a");
    EXPECT_FALSE(got.isConflictCopy);

    // 陈旧 remote（docRev <= local.docRev）不覆盖本地。
    TodoItem stale = remote;
    stale.title = "stale";
    stale.docRev = 1;
    stale.lastWriter = "node_b";
    ASSERT_TRUE(store.mergeRemoteTodo(stale, 1, conflict, &err)) << err;
    EXPECT_TRUE(conflict.todoId.empty());
    ASSERT_TRUE(store.getTodo("todo-ff", got));
    EXPECT_EQ(got.title, "v2 from node_a");
    EXPECT_EQ(got.docRev, 2u);
    EXPECT_EQ(store.listTodos(false).size(), 1u);
}

// 并行冲突：node_a 与 node_b 同 baseRev=3 改同一 todo_id → node_a 胜出留原 ID 且 docRev=5，
// node_b 内容落入 `[冲突副本] ` 新条目；laptop vs node_a 时 laptop 胜出。
TEST(AssistantStore, ConcurrentConflictFollowsDeterministicNodeOrderAndCreatesConflictCopy) {
    const auto path = makeTestStorePath(L"conflict_order");
    AssistantStore store(path);
    std::string err;

    // 基线 docRev=3（laptop 三次编辑）。
    TodoItem t;
    t.todoId = "todo-c1";
    t.lastWriter = "laptop";
    TodoItem saved;
    for (int i = 1; i <= 3; ++i) {
        t.title = "base-v" + std::to_string(i);
        ASSERT_TRUE(store.upsertLocalTodo(t, saved, &err)) << err;
        ASSERT_EQ(saved.docRev, static_cast<std::uint64_t>(i));
    }
    ASSERT_EQ(saved.docRev, 3u);

    // 本地（node_a）基于 rev3 改出 rev4。
    TodoItem localEdit = saved;
    localEdit.title = "node_a edit";
    localEdit.note = "from A";
    localEdit.lastWriter = "node_a";
    ASSERT_TRUE(store.upsertLocalTodo(localEdit, saved, &err)) << err;
    ASSERT_EQ(saved.docRev, 4u);

    // 远端 node_b 同样基于 baseRev=3 改出 docRev=4。
    TodoItem remote;
    remote.todoId = "todo-c1";
    remote.title = "node_b edit";
    remote.note = "from B";
    remote.completed = true;
    remote.deleted = false;
    remote.docRev = 4;
    remote.lastWriter = "node_b";

    TodoItem conflictCopy;
    ASSERT_TRUE(store.mergeRemoteTodo(remote, 3, conflictCopy, &err)) << err;

    // 原 ID 保留 node_a 内容，docRev = max(4,4)+1 = 5。
    TodoItem winner;
    ASSERT_TRUE(store.getTodo("todo-c1", winner));
    EXPECT_EQ(winner.title, "node_a edit");
    EXPECT_EQ(winner.note, "from A");
    EXPECT_EQ(winner.docRev, 5u);
    EXPECT_EQ(winner.lastWriter, "node_a");
    EXPECT_FALSE(winner.isConflictCopy);

    // 败方 node_b 克隆为 `[冲突副本] ` 新条目。
    ASSERT_FALSE(conflictCopy.todoId.empty());
    EXPECT_NE(conflictCopy.todoId, "todo-c1");
    EXPECT_TRUE(conflictCopy.isConflictCopy);
    EXPECT_EQ(conflictCopy.lastWriter, "node_b");
    EXPECT_EQ(conflictCopy.title.rfind("[冲突副本] ", 0), 0u) << conflictCopy.title;
    EXPECT_NE(conflictCopy.title.find("node_b edit"), std::string::npos) << conflictCopy.title;
    EXPECT_EQ(conflictCopy.note, "from B");
    EXPECT_TRUE(conflictCopy.completed);

    const auto todos = store.listTodos(false);
    ASSERT_EQ(todos.size(), 2u);
    const TodoItem* cloned = findTodo(todos, conflictCopy.todoId);
    ASSERT_NE(cloned, nullptr);
    EXPECT_TRUE(cloned->isConflictCopy);
    EXPECT_EQ(cloned->title, conflictCopy.title);

    // laptop vs node_a：laptop 胜出。
    TodoItem t2;
    t2.todoId = "todo-c2";
    t2.title = "c2 base";
    t2.lastWriter = "laptop";
    TodoItem s2;
    ASSERT_TRUE(store.upsertLocalTodo(t2, s2, &err)) << err;
    ASSERT_EQ(s2.docRev, 1u);
    TodoItem laptopEdit = s2;
    laptopEdit.title = "laptop edit";
    laptopEdit.lastWriter = "laptop";
    ASSERT_TRUE(store.upsertLocalTodo(laptopEdit, s2, &err)) << err;
    ASSERT_EQ(s2.docRev, 2u);

    TodoItem nodeARemote;
    nodeARemote.todoId = "todo-c2";
    nodeARemote.title = "node_a edit 2";
    nodeARemote.docRev = 2;
    nodeARemote.lastWriter = "node_a";
    TodoItem conflict2;
    ASSERT_TRUE(store.mergeRemoteTodo(nodeARemote, 1, conflict2, &err)) << err;
    TodoItem winner2;
    ASSERT_TRUE(store.getTodo("todo-c2", winner2));
    EXPECT_EQ(winner2.title, "laptop edit");
    EXPECT_EQ(winner2.docRev, 3u);
    EXPECT_EQ(winner2.lastWriter, "laptop");
    ASSERT_FALSE(conflict2.todoId.empty());
    EXPECT_TRUE(conflict2.isConflictCopy);
    EXPECT_EQ(conflict2.title.rfind("[冲突副本] ", 0), 0u) << conflict2.title;
    EXPECT_NE(conflict2.title.find("node_a edit 2"), std::string::npos) << conflict2.title;
}

// 未知 card_type 原样保留，原子写盘后重载一致；private_unlocked 仅 includePrivate=true 可见。
TEST(AssistantStore, UnknownCardTypePreservedAcrossAtomicReload) {
    const auto path = makeTestStorePath(L"cards");
    AssistantStore store(path);
    std::string err;

    FeedCardEnvelope card;
    card.cardId = "future:1";
    card.cardType = "future_widget_v9";
    card.source = "ai.llm";
    card.visibility = "private_unlocked";
    card.priority = 77;
    card.docRev = 4;
    card.issuedUtcMs = 1796515200000LL;
    card.ttlSec = 3600;
    card.title = "未来卡片";
    card.summary = "摘要";
    card.payloadJson = "{\"x\":1,\"items\":[\"a\",\"b\"]}";
    ASSERT_TRUE(store.upsertCard(card, &err)) << err;

    FeedCardEnvelope pub;
    pub.cardId = "weather:default";
    pub.cardType = "weather";
    pub.source = "builtin.weather";
    pub.visibility = "public_lockscreen";
    pub.priority = 50;
    pub.docRev = 1;
    pub.issuedUtcMs = 1796515200100LL;
    pub.ttlSec = 600;
    pub.title = "今日天气";
    pub.summary = "晴";
    pub.payloadJson = "{}";
    ASSERT_TRUE(store.upsertCard(pub, &err)) << err;

    ASSERT_TRUE(store.saveAtomic(&err)) << err;
    EXPECT_TRUE(std::filesystem::exists(path));

    AssistantStore reloaded(path);
    ASSERT_TRUE(reloaded.load(&err)) << err;

    const auto all = reloaded.listCards(true);
    ASSERT_EQ(all.size(), 2u);
    const FeedCardEnvelope* future = nullptr;
    const FeedCardEnvelope* weather = nullptr;
    for (const auto& c : all) {
        if (c.cardId == "future:1") future = &c;
        if (c.cardId == "weather:default") weather = &c;
    }
    ASSERT_NE(future, nullptr);
    ASSERT_NE(weather, nullptr);
    EXPECT_EQ(future->cardType, "future_widget_v9");
    EXPECT_EQ(future->source, "ai.llm");
    EXPECT_EQ(future->visibility, "private_unlocked");
    EXPECT_EQ(future->priority, 77);
    EXPECT_EQ(future->docRev, 4u);
    EXPECT_EQ(future->issuedUtcMs, 1796515200000LL);
    EXPECT_EQ(future->ttlSec, 3600);
    EXPECT_EQ(future->title, "未来卡片");
    EXPECT_EQ(future->summary, "摘要");
    EXPECT_EQ(future->payloadJson, "{\"x\":1,\"items\":[\"a\",\"b\"]}");

    const auto publicOnly = reloaded.listCards(false);
    ASSERT_EQ(publicOnly.size(), 1u);
    EXPECT_EQ(publicOnly[0].cardId, "weather:default");
    EXPECT_EQ(publicOnly[0].visibility, "public_lockscreen");
}

// PIN 信封持久化不含明文、重载后可校验、版本降级被拒绝；策略默认值与原子重载一致。
TEST(AssistantStore, PinEnvelopesPersistWithoutPlaintextAndRejectVersionDowngrade) {
    const auto path = makeTestStorePath(L"pins_policy");
    AssistantStore store(path);
    std::string err;

    // 默认策略。
    const LockPolicyConfig defaults = store.getPolicy();
    EXPECT_TRUE(containsString(defaults.publicLockCardTypes, "weather"));
    EXPECT_TRUE(containsString(defaults.publicLockCardTypes, "holiday"));
    EXPECT_TRUE(containsString(defaults.publicLockCardTypes, "almanac"));
    EXPECT_TRUE(containsString(defaults.mirrorWhitelistPackages, "ph.spacedesk.beta"));
    EXPECT_EQ(defaults.autoLockIdleSec, 300);

    PinKdfEnvelope regular;
    ASSERT_TRUE(derivePinEnvelope("804213", 3, false, regular, err)) << err;
    ASSERT_TRUE(store.setRegularPin(regular, &err)) << err;
    PinKdfEnvelope emergency;
    ASSERT_TRUE(derivePinEnvelope("EMERGENCY-9F3A", 1, true, emergency, err)) << err;
    ASSERT_TRUE(store.setEmergencyPin(emergency, &err)) << err;

    LockPolicyConfig policy = defaults;
    policy.authorizedUserIds = {"u_alice", "u_bob"};
    policy.autoLockIdleSec = 123;
    policy.faceLockThreshold = 0.8;
    ASSERT_TRUE(store.setPolicy(policy, &err)) << err;

    ASSERT_TRUE(store.saveAtomic(&err)) << err;
    const std::string raw = readFileText(path);
    EXPECT_EQ(raw.find("804213"), std::string::npos) << "明文常规 PIN 不得落盘";
    EXPECT_EQ(raw.find("EMERGENCY-9F3A"), std::string::npos) << "明文保底 PIN 不得落盘";
    EXPECT_NE(raw.find("saltB64"), std::string::npos);

    AssistantStore reloaded(path);
    ASSERT_TRUE(reloaded.load(&err)) << err;

    PinKdfEnvelope loadedRegular;
    ASSERT_TRUE(reloaded.getRegularPin(loadedRegular));
    EXPECT_EQ(loadedRegular.version, 3u);
    EXPECT_EQ(loadedRegular.iterations, kDefaultPinPbkdf2Iterations);
    EXPECT_FALSE(loadedRegular.isEmergency);
    EXPECT_TRUE(verifyPinEnvelope("804213", loadedRegular, err)) << err;
    EXPECT_FALSE(verifyPinEnvelope("804214", loadedRegular, err));

    PinKdfEnvelope loadedEmergency;
    ASSERT_TRUE(reloaded.getEmergencyPin(loadedEmergency));
    EXPECT_EQ(loadedEmergency.version, 1u);
    EXPECT_TRUE(loadedEmergency.isEmergency);
    EXPECT_TRUE(verifyPinEnvelope("EMERGENCY-9F3A", loadedEmergency, err)) << err;

    const LockPolicyConfig loadedPolicy = reloaded.getPolicy();
    EXPECT_EQ(loadedPolicy.authorizedUserIds, (std::vector<std::string>{"u_alice", "u_bob"}));
    EXPECT_EQ(loadedPolicy.autoLockIdleSec, 123);
    EXPECT_NEAR(loadedPolicy.faceLockThreshold, 0.8, 1e-9);

    // 版本降级：常规 PIN v2 < v3 必须拒绝且不覆盖既有信封。
    PinKdfEnvelope downgraded = regular;
    downgraded.version = 2;
    EXPECT_FALSE(reloaded.setRegularPin(downgraded, &err));
    EXPECT_EQ(err, "pin_version_downgrade");
    PinKdfEnvelope stillRegular;
    ASSERT_TRUE(reloaded.getRegularPin(stillRegular));
    EXPECT_EQ(stillRegular.version, 3u);
    EXPECT_EQ(stillRegular.hashB64, regular.hashB64);

    // 保底 PIN 同样拒绝降级。
    PinKdfEnvelope emergencyDowngrade = emergency;
    emergencyDowngrade.version = 0;
    EXPECT_FALSE(reloaded.setEmergencyPin(emergencyDowngrade, &err));
    EXPECT_EQ(err, "pin_version_downgrade");

    // 更高版本可正常覆盖。
    PinKdfEnvelope regularV4 = regular;
    regularV4.version = 4;
    ASSERT_TRUE(reloaded.setRegularPin(regularV4, &err)) << err;
    ASSERT_TRUE(reloaded.saveAtomic(&err)) << err;
    AssistantStore reloaded2(path);
    ASSERT_TRUE(reloaded2.load(&err)) << err;
    PinKdfEnvelope finalRegular;
    ASSERT_TRUE(reloaded2.getRegularPin(finalRegular));
    EXPECT_EQ(finalRegular.version, 4u);
}
