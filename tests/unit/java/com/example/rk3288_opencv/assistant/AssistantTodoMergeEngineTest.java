package com.example.rk3288_opencv.assistant;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotEquals;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;

import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;

import java.util.List;

/** A3-1：待办冲突副本合并内核（与 C++ Task A2-1 同一组向量逐字对齐）。 */
public class AssistantTodoMergeEngineTest {

    @Rule
    public TemporaryFolder tmp = new TemporaryFolder();

    private static AssistantTodoItem todo(String id, String title, long rev, String writer) {
        AssistantTodoItem t = new AssistantTodoItem();
        t.todoId = id;
        t.title = title;
        t.docRev = rev;
        t.lastWriter = writer;
        return t;
    }

    @Test
    public void mergeFastForwardUpdatesWithoutConflictCopy() {
        AssistantTodoItem local = todo("todo-ff", "v1", 1, "laptop");
        local.note = "note-v1";

        AssistantTodoItem remote = todo("todo-ff", "v2 from node_a", 2, "node_a");
        remote.note = "note-v1";
        remote.completed = true;

        AssistantTodoMergeEngine.MergeResult result =
                AssistantTodoMergeEngine.merge(local, remote, 1, "node_a");
        assertFalse(result.conflict);
        assertNull(result.conflictCopy);
        assertEquals("todo-ff", result.effective.todoId);
        assertEquals("v2 from node_a", result.effective.title);
        assertEquals("note-v1", result.effective.note);
        assertTrue(result.effective.completed);
        assertEquals(2, result.effective.docRev);
        assertEquals("node_a", result.effective.lastWriter);
        assertFalse(result.effective.isConflictCopy);

        // 陈旧 remote（docRev <= local.docRev 且不超过 baseRev）不覆盖本地。
        AssistantTodoItem stale = todo("todo-ff", "stale", 1, "node_b");
        AssistantTodoMergeEngine.MergeResult staleResult =
                AssistantTodoMergeEngine.merge(result.effective, stale, 1, "node_a");
        assertFalse(staleResult.conflict);
        assertNull(staleResult.conflictCopy);
        assertEquals("v2 from node_a", staleResult.effective.title);
        assertEquals(2, staleResult.effective.docRev);
    }

    @Test
    public void concurrentConflictFollowsDeterministicNodeOrderAndCreatesConflictCopy() {
        // node_a 与 node_b 同 baseRev=3 改同一 todo_id → node_a 胜出留原 ID 且 docRev=5，
        // node_b 内容落入 `[冲突副本] ` 新条目。
        AssistantTodoItem local = todo("todo-c1", "node_a edit", 4, "node_a");
        local.note = "from A";
        AssistantTodoItem remote = todo("todo-c1", "node_b edit", 4, "node_b");
        remote.note = "from B";
        remote.completed = true;

        AssistantTodoMergeEngine.MergeResult result =
                AssistantTodoMergeEngine.merge(local, remote, 3, "node_a");
        assertTrue(result.conflict);
        assertEquals("todo-c1", result.effective.todoId);
        assertEquals("node_a edit", result.effective.title);
        assertEquals("from A", result.effective.note);
        assertEquals(5, result.effective.docRev);
        assertEquals("node_a", result.effective.lastWriter);
        assertFalse(result.effective.isConflictCopy);

        assertNotNull(result.conflictCopy);
        assertNotEquals("todo-c1", result.conflictCopy.todoId);
        assertFalse(result.conflictCopy.todoId.isEmpty());
        assertTrue(result.conflictCopy.isConflictCopy);
        assertEquals("[冲突副本] node_b edit", result.conflictCopy.title);
        assertEquals("from B", result.conflictCopy.note);
        assertTrue(result.conflictCopy.completed);
        assertEquals("node_b", result.conflictCopy.lastWriter);
        assertEquals(1, result.conflictCopy.docRev);

        // laptop vs node_a：laptop 胜出。
        AssistantTodoItem laptopLocal = todo("todo-c2", "laptop edit", 2, "laptop");
        AssistantTodoItem nodeARemote = todo("todo-c2", "node_a edit 2", 2, "node_a");
        AssistantTodoMergeEngine.MergeResult result2 =
                AssistantTodoMergeEngine.merge(laptopLocal, nodeARemote, 1, "laptop");
        assertTrue(result2.conflict);
        assertEquals("todo-c2", result2.effective.todoId);
        assertEquals("laptop edit", result2.effective.title);
        assertEquals(3, result2.effective.docRev);
        assertEquals("laptop", result2.effective.lastWriter);
        assertNotNull(result2.conflictCopy);
        assertTrue(result2.conflictCopy.isConflictCopy);
        assertEquals("[冲突副本] node_a edit 2", result2.conflictCopy.title);
        assertEquals("node_a", result2.conflictCopy.lastWriter);
        assertNotEquals("todo-c2", result2.conflictCopy.todoId);

        // 未知 todoId（local=null）：直接采用 remote。
        AssistantTodoMergeEngine.MergeResult inserted =
                AssistantTodoMergeEngine.merge(null, todo("todo-new", "新待办", 1, "node_b"), 0, "node_a");
        assertFalse(inserted.conflict);
        assertNull(inserted.conflictCopy);
        assertEquals("todo-new", inserted.effective.todoId);
        assertEquals("新待办", inserted.effective.title);
    }

    @Test
    public void localStorePersistsMergeResultAtomically() throws Exception {
        java.io.File file = new java.io.File(tmp.newFolder("assistant-store"), "assistant_store_v1.txt");
        AssistantLocalStore store = new AssistantLocalStore(file);
        store.load();

        AssistantTodoItem draft = todo("", "买菜", 0, "laptop");
        draft.note = "牛奶";
        AssistantTodoItem saved = store.upsertLocal(draft, "laptop");
        assertFalse(saved.todoId.isEmpty());
        assertEquals(1, saved.docRev);
        assertEquals("laptop", saved.lastWriter);

        // 同 ID 再编辑：docRev 递增。
        AssistantTodoItem edit = saved.copy();
        edit.title = "买菜（改）";
        AssistantTodoItem edited = store.upsertLocal(edit, "laptop");
        assertEquals(2, edited.docRev);
        assertEquals("买菜（改）", edited.title);

        // 并发冲突：本地 laptop 胜出保留原 ID，远端 node_a 落入 `[冲突副本] ` 新条目并落盘。
        AssistantTodoItem remote = todo(edited.todoId, "node_a 编辑", 2, "node_a");
        AssistantTodoMergeEngine.MergeResult merged = store.mergeRemote(remote, 1, "laptop");
        assertTrue(merged.conflict);
        assertNotNull(merged.conflictCopy);
        store.save();

        AssistantLocalStore reloaded = new AssistantLocalStore(file);
        reloaded.load();
        List<AssistantTodoItem> active = reloaded.listTodos(false);
        assertEquals(2, active.size());
        AssistantTodoItem original = reloaded.getTodo(edited.todoId);
        assertNotNull(original);
        assertEquals("买菜（改）", original.title);
        assertEquals(3, original.docRev);
        assertEquals("laptop", original.lastWriter);
        assertEquals("牛奶", original.note);
        AssistantTodoItem copy = reloaded.getTodo(merged.conflictCopy.todoId);
        assertNotNull(copy);
        assertTrue(copy.isConflictCopy);
        assertEquals("[冲突副本] node_a 编辑", copy.title);
        assertEquals("node_a", copy.lastWriter);
        assertEquals(1, copy.docRev);
        assertFalse("冲突副本标题不得重复加前缀",
                copy.title.startsWith("[冲突副本] [冲突副本]"));
    }

    @Test
    public void localEditUpdatesLastWriterToLocalNodeId() throws Exception {
        java.io.File file = new java.io.File(tmp.newFolder("assistant-last-writer"), "assistant_store_v1.txt");
        AssistantLocalStore store = new AssistantLocalStore(file);
        store.load();

        // 先放入一条由 laptop 写入的待办，模拟从笔记本同步而来的条目。
        AssistantTodoItem seed = todo("todo-lw", "原始标题", 0, "laptop");
        seed.note = "原始备注";
        AssistantTodoItem created = store.upsertLocal(seed, "laptop");
        assertEquals("laptop", created.lastWriter);
        assertEquals(1L, created.docRev);

        // 勾选：本地编辑必须把归属改写为当前节点。
        AssistantTodoItem checked = store.getTodo("todo-lw");
        assertNotNull(checked);
        checked.completed = true;
        AssistantTodoItem afterCheck = store.upsertLocal(checked, "node_a");
        assertEquals("node_a", afterCheck.lastWriter);
        assertEquals(2L, afterCheck.docRev);
        assertEquals("node_a", store.getTodo("todo-lw").lastWriter);

        // 删除
        AssistantTodoItem deleted = store.getTodo("todo-lw");
        deleted.deleted = true;
        AssistantTodoItem afterDelete = store.upsertLocal(deleted, "node_a");
        assertEquals("node_a", afterDelete.lastWriter);
        assertEquals(3L, afterDelete.docRev);
        assertEquals("node_a", store.getTodo("todo-lw").lastWriter);

        // 改标题
        AssistantTodoItem renamed = store.getTodo("todo-lw");
        renamed.deleted = false;
        renamed.title = "新标题";
        AssistantTodoItem afterRename = store.upsertLocal(renamed, "node_a");
        assertEquals("node_a", afterRename.lastWriter);
        assertEquals(4L, afterRename.docRev);
        assertEquals("新标题", afterRename.title);

        // 本地节点 ID 非法时回退到 draft.lastWriter（合法值）。
        AssistantTodoItem fallback = store.getTodo("todo-lw");
        fallback.lastWriter = "laptop";
        AssistantTodoItem fallbackSaved = store.upsertLocal(fallback, "invalid");
        assertEquals("laptop", fallbackSaved.lastWriter);
        assertEquals(5L, fallbackSaved.docRev);

        store.save();
        AssistantLocalStore reloaded = new AssistantLocalStore(file);
        reloaded.load();
        AssistantTodoItem persisted = reloaded.getTodo("todo-lw");
        assertNotNull(persisted);
        assertEquals("laptop", persisted.lastWriter);
        assertEquals(5L, persisted.docRev);
        assertEquals("新标题", persisted.title);
        assertTrue(persisted.completed);
        assertFalse(persisted.deleted);
    }
}
