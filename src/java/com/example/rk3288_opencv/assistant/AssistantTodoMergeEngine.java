package com.example.rk3288_opencv.assistant;

import java.util.UUID;

/**
 * 待办逻辑版本号冲突副本合并内核（A3-1），与 C++ Task A2-1 语义逐字对齐：
 * <ul>
 *   <li>无冲突快进：remote.baseRev == local.docRev 且 remote.docRev &gt; local.docRev → 直接采用 remote；</li>
 *   <li>陈旧版本或 base 快照不覆盖本地；</li>
 *   <li>并行分叉：固定节点序 {@code laptop > node_a > node_b}（同节点取较新 docRev，再同保留本地），
 *       胜方保留原 todoId 且 {@code docRev = max(local, remote) + 1}，败方克隆为新 UUID、
 *       标题加 {@code [冲突副本] } 前缀且 {@code isConflictCopy=true}、{@code docRev=1}。</li>
 * </ul>
 */
public final class AssistantTodoMergeEngine {

    public static final String NODE_LAPTOP = "laptop";
    public static final String NODE_A = "node_a";
    public static final String NODE_B = "node_b";
    public static final String CONFLICT_COPY_PREFIX = "[冲突副本] ";

    private AssistantTodoMergeEngine() {}

    public static final class MergeResult {
        public final AssistantTodoItem effective;
        public final AssistantTodoItem conflictCopy;
        public final boolean conflict;

        MergeResult(AssistantTodoItem effective, AssistantTodoItem conflictCopy, boolean conflict) {
            this.effective = effective;
            this.conflictCopy = conflictCopy;
            this.conflict = conflict;
        }
    }

    static boolean isValidNodeId(String nodeId) {
        return writerRank(nodeId) < 99;
    }

    private static int writerRank(String writer) {
        if (NODE_LAPTOP.equals(writer)) return 0;
        if (NODE_A.equals(writer)) return 1;
        if (NODE_B.equals(writer)) return 2;
        return 99;
    }

    static String withConflictPrefix(String title) {
        String safe = AssistantTodoItem.nz(title);
        if (safe.startsWith(CONFLICT_COPY_PREFIX)) {
            return safe;
        }
        return CONFLICT_COPY_PREFIX + safe;
    }

    /**
     * 合并远端待办。
     *
     * @param local        本地当前条目；为 null 表示未知 todoId，直接采用 remote
     * @param remote       远端条目（lastWriter 必须为 laptop/node_a/node_b，docRev 必须 &gt; 0）
     * @param baseRev      远端本次修改所基于的版本
     * @param localNodeId  本地节点 ID（local.lastWriter 为空时作为兜底写入方）
     */
    public static MergeResult merge(AssistantTodoItem local, AssistantTodoItem remote, long baseRev,
                                    String localNodeId) {
        if (remote == null) {
            throw new IllegalArgumentException("remote == null");
        }
        if (AssistantTodoItem.nz(remote.todoId).isEmpty()) {
            throw new IllegalArgumentException("remote.todoId is empty");
        }
        final String remoteWriter = AssistantTodoItem.nz(remote.lastWriter);
        if (!isValidNodeId(remoteWriter)) {
            throw new IllegalArgumentException("invalid remote.lastWriter: " + remoteWriter);
        }
        if (remote.docRev <= 0L) {
            throw new IllegalArgumentException("invalid remote.docRev: " + remote.docRev);
        }
        if (local == null) {
            return new MergeResult(remote.copy(), null, false);
        }

        String localWriter = AssistantTodoItem.nz(local.lastWriter);
        if (localWriter.isEmpty()) {
            localWriter = AssistantTodoItem.nz(localNodeId);
        }
        if (!isValidNodeId(localWriter)) {
            throw new IllegalArgumentException("invalid local writer: " + localWriter);
        }

        // 幂等重放。
        if (remote.docRev == local.docRev && remote.sameContentAs(local)) {
            return new MergeResult(local.copy(), null, false);
        }
        // 无冲突快进。
        if (baseRev == local.docRev && remote.docRev > local.docRev) {
            return new MergeResult(remote.copy(), null, false);
        }
        // 陈旧版本或 base 快照（非编辑）不覆盖本地。
        if (remote.docRev <= local.docRev && remote.docRev <= baseRev) {
            return new MergeResult(local.copy(), null, false);
        }

        // 并行分叉。
        final int localRank = writerRank(localWriter);
        final int remoteRank = writerRank(remoteWriter);
        boolean remoteWins = remoteRank < localRank;
        if (remoteRank == localRank) {
            remoteWins = remote.docRev > local.docRev;
        }
        final AssistantTodoItem winner = remoteWins ? remote : local;
        final AssistantTodoItem loser = remoteWins ? local : remote;
        final String winnerWriter = remoteWins ? remoteWriter : localWriter;
        final String loserWriter = remoteWins ? localWriter : remoteWriter;

        AssistantTodoItem effective = winner.copy();
        effective.docRev = Math.max(local.docRev, remote.docRev) + 1;
        effective.lastWriter = winnerWriter;

        AssistantTodoItem clone = loser.copy();
        clone.todoId = UUID.randomUUID().toString();
        clone.title = withConflictPrefix(clone.title);
        clone.isConflictCopy = true;
        clone.docRev = 1L;
        clone.lastWriter = loserWriter;

        return new MergeResult(effective, clone, true);
    }
}
