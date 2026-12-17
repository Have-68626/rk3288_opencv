package com.example.rk3288_opencv.assistant;

/**
 * 待办条目（A3-1，与 C++ Task A2-1 的 TodoItem 字段逐一对齐）。
 * 逻辑版本号 docRev 单调递增；墓碑用 deleted 表示；冲突副本以 isConflictCopy 标记。
 */
public final class AssistantTodoItem {
    public String todoId = "";
    public String title = "";
    public String note = "";
    public boolean completed = false;
    public boolean deleted = false;
    public long docRev = 0L;
    public String lastWriter = "";
    public boolean isConflictCopy = false;

    public AssistantTodoItem() {}

    public AssistantTodoItem copy() {
        AssistantTodoItem c = new AssistantTodoItem();
        c.todoId = todoId;
        c.title = title;
        c.note = note;
        c.completed = completed;
        c.deleted = deleted;
        c.docRev = docRev;
        c.lastWriter = lastWriter;
        c.isConflictCopy = isConflictCopy;
        return c;
    }

    static String nz(String value) {
        return value == null ? "" : value;
    }

    boolean sameContentAs(AssistantTodoItem other) {
        if (other == null) {
            return false;
        }
        return nz(title).equals(nz(other.title))
                && nz(note).equals(nz(other.note))
                && completed == other.completed
                && deleted == other.deleted
                && isConflictCopy == other.isConflictCopy;
    }
}
