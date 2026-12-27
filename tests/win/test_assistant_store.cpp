// A2-1：待办逻辑版本号冲突副本引擎与通用卡片持久化存储。
// 合并语义（设计规格 §5.3）：
// - 无冲突快进：remote.baseRev == local.docRev 且 remote.docRev > local.docRev → 直接覆盖；
// - 并行冲突：固定节点序 laptop > node_a > node_b，胜方保留原 todoId 且 docRev = max + 1，
//   败方克隆为 `[冲突副本] ` 新条目；陈旧版本不覆盖本地。

#include "vf_service/AssistantStore.h"
#include "vf_service/AssistantCrypto.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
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

// R-05/R-06/R-07/R-09/R-12：落盘失败（.tmp 路径被目录占用）时原子写穿接口返回 false 且内存完全回滚。
TEST(AssistantStore, AtomicWriteRollsBackMemoryOnPersistFailure) {
    const auto path = makeTestStorePath(L"atomic_rollback");
    AssistantStore store(path);
    std::string err;

    // 建立基线状态并成功落盘。
    TodoItem t;
    t.todoId = "todo-rb";
    t.title = "baseline";
    t.note = "note";
    t.lastWriter = "laptop";
    TodoItem saved;
    ASSERT_TRUE(store.upsertLocalTodo(t, saved, &err)) << err;
    LockPolicyConfig policy = store.getPolicy();
    policy.autoLockIdleSec = 111;
    ASSERT_TRUE(store.setPolicy(policy, &err)) << err;
    PinKdfEnvelope pin;
    ASSERT_TRUE(derivePinEnvelope("804213", 3, false, pin, err)) << err;
    ASSERT_TRUE(store.setRegularPin(pin, &err)) << err;
    ASSERT_TRUE(store.saveAtomic(&err)) << err;

    // 用同名目录占住 .tmp 路径：ofstream 打开目录失败 → 每次写穿都返回 write_failed。
    std::filesystem::path tmpPath = path;
    tmpPath += ".tmp";
    std::error_code ec;
    std::filesystem::create_directories(tmpPath, ec);
    ASSERT_TRUE(std::filesystem::is_directory(tmpPath));

    const auto todosBefore = store.listTodos(true);
    const auto policyBefore = store.getPolicy();
    PinKdfEnvelope pinBefore;
    ASSERT_TRUE(store.getRegularPin(pinBefore));

    TodoItem fresh;
    fresh.todoId = "todo-new";
    fresh.title = "new";
    fresh.lastWriter = "laptop";
    TodoItem out;
    EXPECT_FALSE(store.createTodoAtomic(fresh, out, &err));
    EXPECT_EQ(err, "write_failed");

    TodoPatch patch;
    patch.hasTitle = true;
    patch.title = "edited";
    patch.hasCompleted = true;
    patch.completed = true;
    EXPECT_FALSE(store.patchTodoAtomic("todo-rb", patch, out, &err));
    EXPECT_EQ(err, "write_failed");

    EXPECT_FALSE(store.deleteTodoAtomic("todo-rb", out, &err));
    EXPECT_EQ(err, "write_failed");

    LockPolicyConfig newPolicy = policyBefore;
    newPolicy.autoLockIdleSec = 222;
    EXPECT_FALSE(store.setPolicyAtomic(newPolicy, &err));
    EXPECT_EQ(err, "write_failed");

    // R-05：策略部分更新落盘失败同样回滚（savedOut 不赋值）。
    PolicyPatch policyPatch;
    policyPatch.hasAutoLockIdleSec = true;
    policyPatch.autoLockIdleSec = 222;
    policyPatch.hasFaceLockThreshold = true;
    policyPatch.faceLockThreshold = 0.5;
    LockPolicyConfig policyOut;
    policyOut.autoLockIdleSec = -7;  // 失败时不得被覆盖
    EXPECT_FALSE(store.patchPolicyAtomic(policyPatch, policyOut, &err));
    EXPECT_EQ(err, "write_failed");
    EXPECT_EQ(policyOut.autoLockIdleSec, -7);

    FeedCardEnvelope card;
    card.cardId = "c-rb";
    card.cardType = "weather";
    card.source = "ext.agent";
    card.visibility = "private_unlocked";
    card.docRev = 1;
    ASSERT_TRUE(store.listCards(true).empty());
    FeedCardEnvelope cardOut;
    const CardWriteContext adminCaller{true, true};
    EXPECT_FALSE(store.upsertCardAtomic(card, adminCaller, cardOut, &err));
    EXPECT_EQ(err, "write_failed");

    PinKdfEnvelope pinNext = pin;
    pinNext.version = 4;
    EXPECT_FALSE(store.setRegularPinAtomic(pinNext, &err));
    EXPECT_EQ(err, "write_failed");
    EXPECT_FALSE(store.setEmergencyPinAtomic(pinNext, &err));
    EXPECT_EQ(err, "write_failed");

    // 内存状态与失败前完全一致。
    const auto todosAfter = store.listTodos(true);
    ASSERT_EQ(todosAfter.size(), todosBefore.size());
    ASSERT_EQ(todosAfter.size(), 1u);
    EXPECT_EQ(todosAfter[0].todoId, "todo-rb");
    EXPECT_EQ(todosAfter[0].title, "baseline");
    EXPECT_EQ(todosAfter[0].docRev, 1u);
    EXPECT_FALSE(todosAfter[0].deleted);
    EXPECT_FALSE(todosAfter[0].completed);
    EXPECT_EQ(store.getPolicy().autoLockIdleSec, 111);
    PinKdfEnvelope pinAfter;
    ASSERT_TRUE(store.getRegularPin(pinAfter));
    EXPECT_EQ(pinAfter.version, 3u);
    EXPECT_EQ(pinAfter.hashB64, pinBefore.hashB64);
    PinKdfEnvelope emergencyAfter;
    EXPECT_FALSE(store.getEmergencyPin(emergencyAfter));
    EXPECT_TRUE(store.listCards(true).empty());

    // 解除占用后同一原子接口成功落盘。
    std::filesystem::remove_all(tmpPath, ec);
    TodoItem savedNew;
    ASSERT_TRUE(store.createTodoAtomic(fresh, savedNew, &err)) << err;
    EXPECT_EQ(savedNew.docRev, 1u);
    EXPECT_EQ(savedNew.todoId, "todo-new");
    EXPECT_EQ(store.listTodos(true).size(), 2u);
}

// R-09/R-10：同版本（==）与更低版本均拒绝 pin_version_downgrade；无效信封拒绝。
// PIN 字节长度 6..64 属 HTTP 层校验，由 test_assistant_http_api.cpp 覆盖。
TEST(AssistantStore, PinRejectsEqualVersionAndTooShortLength) {
    const auto path = makeTestStorePath(L"pin_equal_version");
    AssistantStore store(path);
    std::string err;

    PinKdfEnvelope regularV3;
    ASSERT_TRUE(derivePinEnvelope("804213", 3, false, regularV3, err)) << err;
    ASSERT_TRUE(store.setRegularPinAtomic(regularV3, &err)) << err;

    // 同版本（== existing.version）必须拒绝且不覆盖既有信封。
    PinKdfEnvelope sameVersion = regularV3;
    EXPECT_FALSE(store.setRegularPinAtomic(sameVersion, &err));
    EXPECT_EQ(err, "pin_version_downgrade");
    PinKdfEnvelope still;
    ASSERT_TRUE(store.getRegularPin(still));
    EXPECT_EQ(still.version, 3u);
    EXPECT_EQ(still.hashB64, regularV3.hashB64);

    // 更低版本拒绝。
    PinKdfEnvelope lower = regularV3;
    lower.version = 2;
    EXPECT_FALSE(store.setRegularPinAtomic(lower, &err));
    EXPECT_EQ(err, "pin_version_downgrade");

    // 既有非原子入口同样拒绝同版本（对齐 Android <= 语义）。
    EXPECT_FALSE(store.setRegularPin(sameVersion, &err));
    EXPECT_EQ(err, "pin_version_downgrade");

    // 更高版本成功。
    PinKdfEnvelope v4 = regularV3;
    v4.version = 4;
    ASSERT_TRUE(store.setRegularPinAtomic(v4, &err)) << err;
    ASSERT_TRUE(store.getRegularPin(still));
    EXPECT_EQ(still.version, 4u);

    // 保底 PIN：同版本拒绝。
    PinKdfEnvelope emergencyV1 = regularV3;
    emergencyV1.version = 1;
    ASSERT_TRUE(store.setEmergencyPinAtomic(emergencyV1, &err)) << err;
    EXPECT_FALSE(store.setEmergencyPinAtomic(emergencyV1, &err));
    EXPECT_EQ(err, "pin_version_downgrade");

    // 无效信封：空盐、摘要非 32 字节（Base64 解码后 16 字节）均拒绝。
    PinKdfEnvelope badSalt = regularV3;
    badSalt.version = 9;
    badSalt.saltB64.clear();
    EXPECT_FALSE(store.setRegularPinAtomic(badSalt, &err));
    EXPECT_EQ(err, "invalid_pin_envelope");

    const std::vector<std::uint8_t> shortHash(16, 0x22);
    std::string shortB64;
    ASSERT_TRUE(base64Encode(shortHash, shortB64));
    PinKdfEnvelope badHash = regularV3;
    badHash.version = 9;
    badHash.hashB64 = shortB64;
    EXPECT_FALSE(store.setRegularPinAtomic(badHash, &err));
    EXPECT_EQ(err, "invalid_pin_envelope");
    ASSERT_TRUE(store.getRegularPin(still));
    EXPECT_EQ(still.version, 4u);
}

// R-05：多线程并发原子更新不同待办与策略、并发新建，全部成功且无更新丢失。
TEST(AssistantStore, ConcurrentTodoAndPolicyUpdatesNeverLoseUpdates) {
    const auto path = makeTestStorePath(L"concurrent");
    AssistantStore store(path);
    std::string err;

    constexpr int kPreCreated = 8;
    for (int i = 0; i < kPreCreated; ++i) {
        TodoItem t;
        t.todoId = "todo-" + std::to_string(i);
        t.title = "title-" + std::to_string(i);
        t.lastWriter = "laptop";
        TodoItem saved;
        ASSERT_TRUE(store.createTodoAtomic(t, saved, &err)) << err;
    }

    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < kPreCreated; ++i) {
        threads.emplace_back([&store, &failures, i] {
            TodoPatch patch;
            patch.hasTitle = true;
            patch.title = "updated-" + std::to_string(i);
            patch.hasCompleted = true;
            patch.completed = true;
            TodoItem saved;
            std::string threadErr;
            if (!store.patchTodoAtomic("todo-" + std::to_string(i), patch, saved, &threadErr)) ++failures;
        });
    }
    for (int i = 0; i < kPreCreated; ++i) {
        threads.emplace_back([&store, &failures, i] {
            TodoItem t;
            t.todoId = "new-" + std::to_string(i);
            t.title = "new-title-" + std::to_string(i);
            TodoItem saved;
            std::string threadErr;
            if (!store.createTodoAtomic(t, saved, &threadErr)) ++failures;
        });
    }
    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([&store, &failures, i] {
            LockPolicyConfig p = store.getPolicy();
            p.autoLockIdleSec = 100 + i;
            std::string threadErr;
            if (!store.setPolicyAtomic(p, &threadErr)) ++failures;
        });
    }
    for (auto& th : threads) th.join();
    EXPECT_EQ(failures.load(), 0);

    const auto todos = store.listTodos(true);
    ASSERT_EQ(todos.size(), static_cast<std::size_t>(kPreCreated * 2));
    for (int i = 0; i < kPreCreated; ++i) {
        const TodoItem* updated = findTodo(todos, "todo-" + std::to_string(i));
        ASSERT_NE(updated, nullptr);
        EXPECT_EQ(updated->title, "updated-" + std::to_string(i));
        EXPECT_TRUE(updated->completed);
        EXPECT_EQ(updated->docRev, 2u);
        EXPECT_EQ(updated->lastWriter, "laptop");
        const TodoItem* created = findTodo(todos, "new-" + std::to_string(i));
        ASSERT_NE(created, nullptr);
        EXPECT_EQ(created->title, "new-title-" + std::to_string(i));
        EXPECT_EQ(created->docRev, 1u);
    }
    const int idle = store.getPolicy().autoLockIdleSec;
    EXPECT_TRUE(idle >= 100 && idle <= 103) << idle;

    // 每次写穿都已落盘：重载结果与内存一致。
    AssistantStore reloaded(path);
    ASSERT_TRUE(reloaded.load(&err)) << err;
    EXPECT_EQ(reloaded.listTodos(true).size(), todos.size());
    EXPECT_EQ(reloaded.getPolicy().autoLockIdleSec, idle);
}

// R-05：多线程并发 partial patch 不同策略字段，单锁合并保留所有字段的最新值、无丢更新。
TEST(AssistantStore, ConcurrentPartialPolicyPatchesNeverLoseUpdates) {
    const auto path = makeTestStorePath(L"policy_partial_patch");
    AssistantStore store(path);
    std::string err;

    // 基线：只改用户列表与阈值，其余保持默认。
    PolicyPatch seed;
    seed.hasAuthorizedUserIds = true;
    seed.authorizedUserIds = {"u_seed"};
    seed.hasFaceLockThreshold = true;
    seed.faceLockThreshold = 0.5;
    LockPolicyConfig saved;
    ASSERT_TRUE(store.patchPolicyAtomic(seed, saved, &err)) << err;
    EXPECT_EQ(saved.autoLockIdleSec, 300);

    std::atomic<int> failures{0};
    std::thread idleWriter([&store, &failures] {
        for (int i = 0; i < 10; ++i) {
            PolicyPatch p;
            p.hasAutoLockIdleSec = true;
            p.autoLockIdleSec = 100 + i;
            LockPolicyConfig out;
            std::string e;
            if (!store.patchPolicyAtomic(p, out, &e)) ++failures;
        }
    });
    std::thread thresholdWriter([&store, &failures] {
        for (int i = 0; i < 10; ++i) {
            PolicyPatch p;
            p.hasFaceLockThreshold = true;
            p.faceLockThreshold = 0.5 + (i + 1) * 0.01;
            LockPolicyConfig out;
            std::string e;
            if (!store.patchPolicyAtomic(p, out, &e)) ++failures;
        }
    });
    std::thread listWriter([&store, &failures] {
        for (int i = 0; i < 10; ++i) {
            PolicyPatch p;
            p.hasAuthorizedUserIds = true;
            p.authorizedUserIds = {"u_final"};
            p.hasMirrorWhitelistPackages = true;
            p.mirrorWhitelistPackages = {"pkg.final"};
            LockPolicyConfig out;
            std::string e;
            if (!store.patchPolicyAtomic(p, out, &e)) ++failures;
        }
    });
    idleWriter.join();
    thresholdWriter.join();
    listWriter.join();
    EXPECT_EQ(failures.load(), 0);

    // 每个线程最近一次写入都必须保留，不能出现旧快照覆盖其它字段。
    const LockPolicyConfig finalPolicy = store.getPolicy();
    EXPECT_EQ(finalPolicy.autoLockIdleSec, 109);
    EXPECT_NEAR(finalPolicy.faceLockThreshold, 0.6, 1e-9);
    EXPECT_EQ(finalPolicy.authorizedUserIds, (std::vector<std::string>{"u_final"}));
    EXPECT_EQ(finalPolicy.mirrorWhitelistPackages, (std::vector<std::string>{"pkg.final"}));
    // 未提交的默认字段保持默认。
    EXPECT_TRUE(containsString(finalPolicy.publicLockCardTypes, "weather"));

    AssistantStore reloaded(path);
    ASSERT_TRUE(reloaded.load(&err)) << err;
    const LockPolicyConfig reloadedPolicy = reloaded.getPolicy();
    EXPECT_EQ(reloadedPolicy.autoLockIdleSec, 109);
    EXPECT_NEAR(reloadedPolicy.faceLockThreshold, 0.6, 1e-9);
    EXPECT_EQ(reloadedPolicy.authorizedUserIds, (std::vector<std::string>{"u_final"}));
    EXPECT_EQ(reloadedPolicy.mirrorWhitelistPackages, (std::vector<std::string>{"pkg.final"}));
}
