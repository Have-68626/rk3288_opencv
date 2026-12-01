package com.example.rk3288_opencv;

import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.lang.reflect.Field;
import java.lang.reflect.GenericArrayType;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.lang.reflect.ParameterizedType;
import java.lang.reflect.Type;
import java.lang.reflect.WildcardType;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;

/**
 * FaceModelManager（任务 14 首批）单元测试：SAF ZIP 导入安全（Zip Slip / 文件数 / 256MiB 上限）、
 * manifest 契约校验、sha256 引脚、原子启用、native 自检门禁、失败保留原配置、profile 切换。
 *
 * <p>后续批次追加（见下文各节标题）：目录替换**事务记录**与提交代次、**提交见证**、**回滚意图标记**、
 * 实例级 {@code FileOps} 注入接缝、{@code .staging/} 暂存布局。本类 javadoc 的上述清单只是首批范围，
 * **不是**本文件覆盖的全部契约。
 *
 * <p>native 依赖通过 {@link FaceModelManager.NativeRuntime} 假实现注入，因此可在纯 JVM 运行，
 * 不加载 so。限额通过包内构造器注入小值，避免真的构造 256MiB 数据。
 */
/** manifest 解析/文件校验域（Task 2.3 拆分；用例自 FaceModelManagerTest 原样迁入）。 */
public class ModelManifestParserTest extends FaceModelManagerTestBase {


    // ---------- ⑤ manifest 定位/校验 ----------

    @Test
    public void importRejectsMissingManifest() throws Exception {
        FakeRuntime rt = new FakeRuntime();
        File dir = tmp.newFolder();
        FaceModelManager m = new FaceModelManager(dir, rt);
        FaceModelManager.Result r = m.importZip(stream(zip(defaultFiles("v1"))), ABI, true);
        assertEquals(FaceModelManager.Status.MISSING_MANIFEST, r.status);
    }

    @Test
    public void importRejectsMultipleManifests() throws Exception {
        FakeRuntime rt = new FakeRuntime();
        File dir = tmp.newFolder();
        FaceModelManager m = new FaceModelManager(dir, rt);
        Map<String, byte[]> files = defaultFiles("v1");
        String manifest = manifest("p1", "[\"arm64-v8a\"]", files, "lic");
        Map<String, byte[]> entries = new LinkedHashMap<>();
        entries.put("a/manifest.json", manifest.getBytes(StandardCharsets.UTF_8));
        entries.put("b/manifest.json", manifest.getBytes(StandardCharsets.UTF_8));
        for (Map.Entry<String, byte[]> e : files.entrySet()) {
            entries.put(e.getKey(), e.getValue());
        }
        assertEquals(FaceModelManager.Status.MANIFEST_INVALID,
                m.importZip(stream(zip(entries)), ABI, true).status);
    }

    @Test
    public void importRejectsAbiMismatch() throws Exception {
        FakeRuntime rt = new FakeRuntime();
        FaceModelManager m = manager(rt);
        Map<String, byte[]> files = defaultFiles("v1");
        String manifest = manifest("p1", "[\"armeabi-v7a\"]", files, "lic");
        FaceModelManager.Result r = m.importZip(stream(zip("", manifest, files)), ABI, true);
        assertEquals(FaceModelManager.Status.ABI_MISMATCH, r.status);
        assertFalse(r.runtimeStatus.isReady());
    }

    @Test
    public void importRejectsSha256Mismatch() throws Exception {
        FakeRuntime rt = new FakeRuntime();
        FaceModelManager m = manager(rt);
        Map<String, byte[]> files = defaultFiles("v1");
        // 先按原始内容生成引脚，再篡改 bin 内容（引脚不变）。
        String manifest = manifest("p1", "[\"arm64-v8a\"]", files, "lic");
        files.put(DET_BIN, "tampered-content".getBytes(StandardCharsets.UTF_8));
        FaceModelManager.Result r = m.importZip(stream(zip("", manifest, files)), ABI, true);
        assertEquals(FaceModelManager.Status.SHA256_MISMATCH, r.status);
    }

    @Test
    public void importRejectsInvalidManifestJson() throws Exception {
        FakeRuntime rt = new FakeRuntime();
        FaceModelManager m = manager(rt);
        Map<String, byte[]> files = defaultFiles("v1");
        FaceModelManager.Result r = m.importZip(stream(zip("", "{not-json", files)), ABI, true);
        assertEquals(FaceModelManager.Status.MANIFEST_INVALID, r.status);
    }

    // ---------- ⑥ 许可确认 ----------

    @Test
    public void importRequiresLicenseAcceptance() throws Exception {
        FakeRuntime rt = new FakeRuntime();
        File dir = tmp.newFolder();
        FaceModelManager m = new FaceModelManager(dir, rt);
        Map<String, byte[]> files = defaultFiles("v1");
        String manifest = manifest("p1", "[\"arm64-v8a\"]", files, "lic");
        FaceModelManager.Result r = m.importZip(stream(zip("", manifest, files)), ABI, false);
        assertEquals(FaceModelManager.Status.LICENSE_NOT_ACCEPTED, r.status);
        assertFalse("未确认许可不得写盘", m.profileDir("p1").exists());
        assertNoTempArtifacts(dir);
    }

    @Test
    public void importSupportsManifestInsideTopLevelDirectory() throws Exception {
        FakeRuntime rt = new FakeRuntime();
        FaceModelManager m = manager(rt);
        Map<String, byte[]> files = defaultFiles("v1");
        String manifest = manifest("nested", "[\"arm64-v8a\"]", files, "lic");
        FaceModelManager.Result r = m.importZip(stream(zip("rk3288_light/", manifest, files)), ABI, true);
        assertTrue(r.message, r.isOk());
        assertTrue(new File(m.profileDir("nested"), FaceModelManager.MANIFEST_FILE_NAME).isFile());
        assertTrue(new File(m.profileDir("nested"), DET_PARAM).isFile());
    }

    /**
     * 同名覆盖 + **旧格式**记录（无代次）+ 新旧并存 ⇒ **证据不足**：保留两份数据与记录、报 ERROR，
     * 并带机器可读的 {@code ambiguousSwapProfileId} 供 UI 给出人工了结入口；
     * 且**不整机砖死**——另一个 profile 的导入不受影响。
     */
    @Test
    public void ambiguousSameNameLegacySiteIsPreservedAndBlocked() throws Exception {
        FakeRuntime rt = new FakeRuntime();
        File dir = tmp.newFolder();
        FaceModelManager m = new FaceModelManager(dir, rt);
        Map<String, byte[]> v1 = defaultFiles("v1");
        assertTrue(m.importZip(stream(zip("", manifest("p1", "[\"arm64-v8a\"]", v1, "lic"), v1)), ABI, true).isOk());
        assertTrue(m.activate("p1", ABI, true).isOk());

        File target = m.profileDir("p1");
        File bak = new File(dir, ".bak_p1");
        assertTrue(target.renameTo(bak));
        Map<String, byte[]> v2 = defaultFiles("v2");
        writeProfileDir(target, manifest("p1", "[\"arm64-v8a\"]", v2, "lic"), v2);
        writeTxnFile(dir, "p1", true, "p1", false);   // 旧格式 + 同名 ⇒ 两历史同形

        FaceRuntimeStatus st = m.status();
        assertFalse("证据不足不得自动收敛", st.isReady());
        assertEquals("必须带机器可读的歧义标记供 UI 给入口", "p1", st.ambiguousSwapProfileId);
        assertTrue("两份数据都必须保留", target.isDirectory() && bak.isDirectory());
        assertTrue("记录必须保留（不得丢弃还原意图）", new File(dir, ".txn_p1").exists());
        assertTrue("文案应指向人工了结，实际=" + st.message,
                st.message.contains("并存") || st.message.contains("歧义"));

        // 不整机砖死：另一个 profile 仍可导入
        Map<String, byte[]> v3 = defaultFiles("v3");
        assertTrue("p1 的歧义不得阻塞 p2",
                m.importZip(stream(zip("", manifest("p2", "[\"arm64-v8a\"]", v3, "lic"), v3)), ABI, true).isOk());
        assertTrue(new File(m.profileDir("p2"), DET_BIN).isFile());
    }

    /**
     * 指针格式兼容：旧格式（裸 profileId）与新格式（{@code profileId=} + {@code txnId=}）都必须
     * 解析出同一 profileId；**非法代次必须降级为「无证据」而不得污染 profileId**。
     */
    @Test
    public void activePointerParsesLegacyAndTokenFormats() throws Exception {
        FakeRuntime rt = new FakeRuntime();
        File dir = tmp.newFolder();
        FaceModelManager m = new FaceModelManager(dir, rt);
        Map<String, byte[]> v1 = defaultFiles("v1");
        assertTrue(m.importZip(stream(zip("", manifest("p1", "[\"arm64-v8a\"]", v1, "lic"), v1)), ABI, true).isOk());

        writeActivePointer(dir, "p1");
        assertEquals("p1", m.activeProfileId());
        assertNull("旧格式无提交证据", readPointerTxnId(dir));

        writeActivePointer(dir, "p1", TXN_A);
        assertEquals("p1", m.activeProfileId());
        assertEquals(TXN_A, readPointerTxnId(dir));

        // 非法代次（长度/字符集不符）不得污染 profileId，也**不得成为提交证据**。
        java.nio.file.Files.write(new File(dir, FaceModelManager.ACTIVE_POINTER_FILE).toPath(),
                "profileId=p1\ntxnId=zzz\n".getBytes(StandardCharsets.UTF_8));
        assertEquals("非法代次不得污染 profileId", "p1", m.activeProfileId());

        // 判别力验证：指针与记录都写**同一个**脏串 "zzz"。若任一侧把它当成代次，两侧相等就会
        // 伪造出「已提交」判定（保留新目录、报 READY）；正确行为是两侧都降级为无证据 ⇒ 走旧格式
        // 路径 ⇒ 同名覆盖判为歧义、保留现场并报 ERROR。
        writeTxnFile(dir, "p1", true, "p1", false, "zzz");
        File target = m.profileDir("p1");
        File bak = new File(dir, ".bak_p1");
        assertTrue(target.renameTo(bak));
        Map<String, byte[]> v2 = defaultFiles("v2");
        writeProfileDir(target, manifest("p1", "[\"arm64-v8a\"]", v2, "lic"), v2);

        FaceRuntimeStatus st = m.status();
        assertFalse("脏代次不得被当成提交证据（否则会误判为已提交而保留新目录）", st.isReady());
        assertEquals("应走旧格式歧义路径", "p1", st.ambiguousSwapProfileId);
    }

    /**
     * **存量暴露**：升级前导入、profileId 含内部控制字符的 profile，状态查询会由 READY 变为
     * 「激活配置 manifest 无效」——因为 `isImportSafeProfileId` 接在 `parse` 上，而 `parse` 也被
     * `buildStatus` 使用。这条后果此前只在文档与 javadoc 里陈述、**无常驻用例**（第三代理指出的
     * 覆盖缺口），本用例把它钉住。
     *
     * <p>用 DEL(0x7F) 而非 {@code \n}/{@code \t}：后者属 Win32 **文件名禁用字符**（0x00-0x1F），
     * 在本机 Windows 测试宿主上根本建不出该目录；DEL 不在禁用集内，故夹具在两平台都能建。判据对
     * 二者一视同仁（都是「C0 控制字符或 DEL」这一条）。
     *
     * <p>对照组用同一夹具结构 + 干净 id，证明 ERROR 确由字符集判据引起，而非夹具本身有问题。
     */
    @Test
    public void existingProfileWithControlCharIdIsReportedAsInvalidManifest() throws Exception {
        FakeRuntime rt = new FakeRuntime();
        File dir = tmp.newFolder();
        FaceModelManager m = new FaceModelManager(dir, rt);
        Map<String, byte[]> v1 = defaultFiles("v1");

        // 对照组：干净 id ⇒ 就绪
        String cleanId = "p1";
        writeProfileDir(m.profileDir(cleanId), manifest(cleanId, "[\"arm64-v8a\"]", v1, "lic"), v1);
        writeActivePointer(dir, cleanId);
        FaceRuntimeStatus ok = m.status();
        assertTrue("对照组应就绪：" + ok.message, ok.isReady());

        // 含 DEL 的 id：manifest 里用 JSON 转义写法，解析后才是真实 DEL
        String badId = "a" + (char) 0x7F + "b";
        String badIdJson = "a\\u007fb";
        writeProfileDir(m.profileDir(badId), manifest(badIdJson, "[\"arm64-v8a\"]", v1, "lic"), v1);
        writeActivePointer(dir, badId);

        FaceRuntimeStatus st = m.status();
        assertFalse("存量含控制字符的 profile 应报 ERROR（不得谎报 READY）", st.isReady());
        assertTrue("应归为 manifest 无效，实际=" + st.message, st.message.contains("manifest 无效"));
        assertTrue("应指出是 profileId 字符非法，实际=" + st.message, st.message.contains("非法字符"));
    }

    @Test
    public void importRejectsReservedProfileId() throws Exception {
        for (String id : new String[]{"active_profile", ".tmp_x", ".bak_y"}) {
            FakeRuntime rt = new FakeRuntime();
            FaceModelManager m = manager(rt);
            Map<String, byte[]> files = defaultFiles("v1");
            String manifest = manifest(id, "[\"arm64-v8a\"]", files, "lic");
            FaceModelManager.Result r = m.importZip(stream(zip("", manifest, files)), ABI, true);
            assertEquals("应拒绝保留 profileId: " + id,
                    FaceModelManager.Status.MANIFEST_INVALID, r.status);
        }
    }

    @Test
    public void activateRejectsReservedProfileId() throws Exception {
        FaceModelManager m = manager(new FakeRuntime());
        assertEquals(FaceModelManager.Status.INVALID_ARGUMENT,
                m.activate("active_profile", ABI, true).status);
        assertEquals(FaceModelManager.Status.INVALID_ARGUMENT,
                m.activate(".tmp_x", ABI, true).status);
    }}
