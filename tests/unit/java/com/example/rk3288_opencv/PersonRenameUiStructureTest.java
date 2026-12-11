package com.example.rk3288_opencv;

import org.junit.Test;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertTrue;

/**
 * 人员重命名 UI 接线的**源码结构守卫**（M4-8，配合仓库层行为测试）。
 *
 * <p>{@code MainActivity} 是 {@code AppCompatActivity}，纯 JVM 不可构造（本仓未引入
 * Robolectric/Mockito），且 {@code RecoveryDialogBoundaryTest} 的探针未覆盖重命名入口交互 ——
 * 沿用 {@link RegistryRecoveryUiStructureTest} 的「源码结构守卫」范式，锁定三条关键接线与顺序：
 * <ol>
 *   <li>{@code showPersonManagementDialog} 定义正按钮 {@code "重命名人员…"}，且回调指向
 *       {@code showRenamePersonPicker(entries, repo, names)}；</li>
 *   <li>{@code promptRenamePerson} 在调用 {@code renamePerson(...)} 之前拒绝空 {@code newId}
 *       （{@code newId.isEmpty()}）与新旧相同（{@code newId.equals(entry.userId)}）；</li>
 *   <li>{@code renamePerson} 严格按 {@code repo.renameUserId(...)} → {@code names.rename(...)}
 *       → {@code refreshGalleryFromRepository(...)} 顺序执行，防止重排导致显示名漏迁移或图库陈旧。</li>
 * </ol>
 *
 * <h2>判别力边界（如实声明 —— 形态判据，非行为覆盖）</h2>
 * 读源码做方法体抽取与顺序匹配，证明不了真机弹窗渲染与用户点击行为。
 * <b>能拦</b>：删除或断开「重命名人员…」按钮回调、删掉或后置空串/同 id 校验、调换
 * {@code renamePerson} 中仓库重命名/显示名迁移/图库刷新三步顺序。
 * <b>拦不住</b>：等价抽取新方法或重命名方法签名可绕开；加解密、回滚与磁盘原子性由仓库层测试覆盖。
 */
public class PersonRenameUiStructureTest {

    private static final String CONTROLLER =
            "src/java/com/example/rk3288_opencv/EnrollmentAndModelUiController.java";

    @Test
    public void personManagementDialogWiresRenamePositiveButtonToPicker() throws IOException {
        String commentsStripped = stripCommentsOnly(readController());
        String method = methodBody(commentsStripped, "private void showPersonManagementDialog(", true);

        List<String> positiveCalls = findAllCallArgs(method, ".setPositiveButton(");
        String renameButtonArgs = null;
        for (String args : positiveCalls) {
            String trimmed = args.trim();
            if (trimmed.startsWith("\"重命名人员…\"")) {
                renameButtonArgs = args;
                break;
            }
        }
        assertNotNull("showPersonManagementDialog 必须定义「重命名人员…」正按钮", renameButtonArgs);

        String argsCode = collapseWhitespace(stripCommentsAndLiterals(renameButtonArgs));
        assertTrue("「重命名人员…」正按钮回调必须调用 showRenamePersonPicker(entries, repo, names)",
                argsCode.contains("showRenamePersonPicker(entries, repo, names)"));
    }

    @Test
    public void promptRenamePersonRejectsEmptyAndUnchangedIdBeforeRename() throws IOException {
        String code = collapseWhitespace(stripCommentsAndLiterals(readController()));
        String body = methodBody(code, "private void promptRenamePerson(", false);

        int emptyCheck = body.indexOf("if (newId.isEmpty())");
        assertTrue("promptRenamePerson 必须校验空 newId (newId.isEmpty())", emptyCheck >= 0);
        String emptyBlock = blockAfterCondition(body, emptyCheck, "newId.isEmpty()");
        assertTrue("空 newId 分支必须 return 拒绝继续", emptyBlock.contains("return;"));

        int sameCheck = body.indexOf("if (newId.equals(entry.userId))");
        assertTrue("promptRenamePerson 必须校验新旧相同 (newId.equals(entry.userId))", sameCheck >= 0);
        String sameBlock = blockAfterCondition(body, sameCheck, "newId.equals(entry.userId)");
        assertTrue("新旧相同分支必须 return 拒绝继续", sameBlock.contains("return;"));

        int renameCall = body.indexOf("renamePerson(entry.userId, newId, repo, names)");
        assertTrue("promptRenamePerson 必须调用 renamePerson(entry.userId, newId, repo, names)",
                renameCall >= 0);
        assertTrue("空 newId 校验必须在 renamePerson(...) 之前", emptyCheck < renameCall);
        assertTrue("新旧相同校验必须在 renamePerson(...) 之前", sameCheck < renameCall);
    }

    @Test
    public void renamePersonMigratesRepoThenDisplayNameThenRefreshesGallery() throws IOException {
        String code = collapseWhitespace(stripCommentsAndLiterals(readController()));
        String body = methodBody(code, "private void renamePerson(", false);

        int repoRename = body.indexOf("repo.renameUserId(");
        assertTrue("renamePerson 必须调用 repo.renameUserId(...)", repoRename >= 0);

        int okBranch = body.indexOf("if (result.isOk())");
        assertTrue("renamePerson 必须在 repo.renameUserId 后检查 result.isOk()", okBranch > repoRename);

        String okBody = blockAfterCondition(body, okBranch, "result.isOk()");
        int namesRename = okBody.indexOf("names.rename(");
        assertTrue("result.isOk() 分支必须调用 names.rename(...)", namesRename >= 0);

        int refreshGallery = okBody.indexOf("refreshGalleryFromRepository(");
        assertTrue("result.isOk() 分支必须调用 refreshGalleryFromRepository(...)", refreshGallery >= 0);

        assertTrue("renamePerson 必须严格按 repo.renameUserId -> names.rename -> refreshGalleryFromRepository 顺序执行",
                namesRename < refreshGallery);
    }

    // ---------- 结构工具（与 RegistryRecoveryUiStructureTest 同法） ----------

    private static String blockAfterCondition(String code, int ifIndex, String label) {
        int brace = code.indexOf('{', ifIndex);
        assertTrue(label + " 分支应有花括号代码块", brace > ifIndex);
        String block = extractBlock(code, brace, false);
        assertNotNull(label + " 代码块花括号应闭合", block);
        return block;
    }

    private static String methodBody(String code, String signaturePrefix, boolean hasStringLiterals) {
        int sig = code.indexOf(signaturePrefix);
        assertTrue("应存在方法: " + signaturePrefix, sig >= 0);
        int openParen = code.indexOf('(', sig);
        int closeParen = findMatchingDelimiter(code, openParen, '(', ')', hasStringLiterals);
        assertTrue("方法签名括号应闭合: " + signaturePrefix, closeParen > openParen);
        int brace = code.indexOf('{', closeParen);
        assertTrue("方法应有方法体: " + signaturePrefix, brace > closeParen);
        String body = extractBlock(code, brace, hasStringLiterals);
        assertNotNull("方法体花括号应闭合: " + signaturePrefix, body);
        return body;
    }

    private static List<String> findAllCallArgs(String code, String callPrefix) {
        List<String> calls = new ArrayList<>();
        int from = 0;
        while (true) {
            int idx = code.indexOf(callPrefix, from);
            if (idx < 0) {
                break;
            }
            int openParen = idx + callPrefix.length() - 1;
            int closeParen = findMatchingDelimiter(code, openParen, '(', ')', true);
            assertTrue("调用括号应闭合: " + callPrefix, closeParen > openParen);
            calls.add(code.substring(openParen + 1, closeParen));
            from = closeParen + 1;
        }
        return calls;
    }

    private static String extractBlock(String text, int openBrace, boolean hasStringLiterals) {
        int closeBrace = findMatchingDelimiter(text, openBrace, '{', '}', hasStringLiterals);
        return closeBrace < 0 ? null : text.substring(openBrace + 1, closeBrace);
    }

    private static int findMatchingDelimiter(String text, int openIndex, char openChar, char closeChar,
            boolean skipStringLiterals) {
        if (openIndex < 0 || openIndex >= text.length() || text.charAt(openIndex) != openChar) {
            return -1;
        }
        int depth = 0;
        final int n = text.length();
        for (int i = openIndex; i < n; i++) {
            char c = text.charAt(i);
            if (skipStringLiterals && (c == '"' || c == '\'')) {
                i = skipLiteralEnd(text, i, c) - 1;
                continue;
            }
            if (c == openChar) {
                depth++;
            } else if (c == closeChar) {
                depth--;
                if (depth == 0) {
                    return i;
                }
            }
        }
        return -1;
    }

    private static int skipLiteralEnd(String src, int quoteStart, char quote) {
        int i = quoteStart + 1;
        final int n = src.length();
        while (i < n && src.charAt(i) != quote) {
            if (src.charAt(i) == '\\') {
                i++;
            }
            i++;
        }
        return Math.min(i + 1, n);
    }

    private static String stripCommentsOnly(String src) {
        StringBuilder out = new StringBuilder(src.length());
        int i = 0;
        final int n = src.length();
        while (i < n) {
            char c = src.charAt(i);
            if (c == '/' && i + 1 < n && src.charAt(i + 1) == '/') {
                while (i < n && src.charAt(i) != '\n') i++;
            } else if (c == '/' && i + 1 < n && src.charAt(i + 1) == '*') {
                i += 2;
                while (i + 1 < n && !(src.charAt(i) == '*' && src.charAt(i + 1) == '/')) i++;
                i = Math.min(i + 2, n);
            } else if (c == '"' || c == '\'') {
                int end = skipLiteralEnd(src, i, c);
                out.append(src, i, end);
                i = end;
            } else {
                out.append(c);
                i++;
            }
        }
        return out.toString();
    }

    private static String stripCommentsAndLiterals(String src) {
        StringBuilder out = new StringBuilder(src.length());
        int i = 0;
        final int n = src.length();
        while (i < n) {
            char c = src.charAt(i);
            if (c == '/' && i + 1 < n && src.charAt(i + 1) == '/') {
                while (i < n && src.charAt(i) != '\n') i++;
            } else if (c == '/' && i + 1 < n && src.charAt(i + 1) == '*') {
                i += 2;
                while (i + 1 < n && !(src.charAt(i) == '*' && src.charAt(i + 1) == '/')) i++;
                i = Math.min(i + 2, n);
            } else if (c == '"' || c == '\'') {
                out.append(' ');
                i = skipLiteralEnd(src, i, c);
            } else {
                out.append(c);
                i++;
            }
        }
        return out.toString();
    }

    private static String collapseWhitespace(String src) {
        StringBuilder out = new StringBuilder(src.length());
        boolean inSpace = false;
        for (int i = 0; i < src.length(); i++) {
            char c = src.charAt(i);
            if (Character.isWhitespace(c)) {
                if (!inSpace) {
                    out.append(' ');
                    inSpace = true;
                }
            } else {
                out.append(c);
                inSpace = false;
            }
        }
        return out.toString().trim();
    }

    private static String readController() throws IOException {
        File controller = new File(findRepoRoot(), CONTROLLER);
        assertTrue("EnrollmentAndModelUiController.java 应存在", controller.isFile());
        return readFile(controller);
    }

    private static String readFile(File f) throws IOException {
        try (FileInputStream in = new FileInputStream(f)) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buf = new byte[8192];
            int read;
            while ((read = in.read(buf)) >= 0) {
                if (read > 0) {
                    out.write(buf, 0, read);
                }
            }
            return new String(out.toByteArray(), StandardCharsets.UTF_8);
        }
    }

    private static File findRepoRoot() {
        File dir = new File(System.getProperty("user.dir", "."));
        while (dir != null) {
            if (new File(dir, CONTROLLER).isFile()) {
                return dir;
            }
            dir = dir.getParentFile();
        }
        throw new IllegalStateException("无法定位仓库根目录");
    }
}
