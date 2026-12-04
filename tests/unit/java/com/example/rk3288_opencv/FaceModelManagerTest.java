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
/**
 * FaceModelManager 公共门面用例（Task 2.3 拆分后保留）：导入/切换/状态/恢复的对外契约与
 * 静态注入接缝守卫。夹具与构造器见 {@link FaceModelManagerTestBase}；其余用例已按域迁往
 * {@code ModelManifestParserTest} / {@code ModelFileRollbackStoreTest} / {@code ModelActivationBridgeTest}。
 */
public class FaceModelManagerTest extends FaceModelManagerTestBase {


    @Test
    public void legacyProfileKeepsOriginalGalleryDirectory() throws Exception {
        FakeRuntime rt = new FakeRuntime();
        File store = tmp.newFolder();
        FaceModelManager m = new FaceModelManager(store, rt);
        Map<String, byte[]> files = defaultFiles("synthetic");
        assertTrue(m.importZip(stream(zip("", manifest("legacy_space", "[\"arm64-v8a\"]", files, "lic"), files)), ABI, true).isOk());
        assertEquals(new File(store.getParentFile(), "face_templates").getAbsolutePath(), rt.lastGalleryDir);
    }

    @Test
    public void rejectedCandidateNeverSelectsItsGallerySpace() throws Exception {
        FakeRuntime runtime = new FakeRuntime();
        FaceModelManager manager = manager(runtime);
        Map<String, byte[]> files = defaultFiles("synthetic");
        String spaceA = String.join("", java.util.Collections.nCopies(64, "a"));
        String spaceB = String.join("", java.util.Collections.nCopies(64, "b"));
        String a = manifest("space_a", "[\"arm64-v8a\"]", files, "lic")
                .replace("\"schemaVersion\":1,", "\"schemaVersion\":1,\"templateSpaceId\":\"" + spaceA + "\",");
        String b = manifest("space_b", "[\"arm64-v8a\"]", files, "lic")
                .replace("\"schemaVersion\":1,", "\"schemaVersion\":1,\"templateSpaceId\":\"" + spaceB + "\",");
        assertTrue(manager.importZip(stream(zip("", a, files)), ABI, true).isOk());
        assertEquals(spaceA, manager.activeTemplateSpaceId(ABI));
        runtime.activateOk = false;
        assertFalse(manager.importZip(stream(zip("", b, files)), ABI, true).isOk());
        assertEquals("暂存候选不能替代生效空间", spaceA, manager.activeTemplateSpaceId(ABI));
        runtime.activateOk = true;
        assertTrue(manager.importZip(stream(zip("", b, files)), ABI, true).isOk());
        assertEquals(spaceB, manager.activeTemplateSpaceId(ABI));
        assertTrue(manager.activate("space_a", ABI, true).isOk());
        assertEquals(spaceA, manager.activeTemplateSpaceId(ABI));
    }

    /**
     * 审计 #6：指针写入失败触发目录回滚时，回滚 rename 的返回值必须被检查且状态一致——
     * 旧目录恢复就位、指针不变、内容为旧版本、不残留 .bak_&lt;id&gt;。
     */
    @Test
    public void pointerWriteFailureRollsBackDirectoryAndKeepsOldProfile() throws Exception {
        FakeRuntime rt = new FakeRuntime();
        File dir = tmp.newFolder();
        FaceModelManager m = new FaceModelManager(dir, rt);
        Map<String, byte[]> v1 = defaultFiles("v1");
        assertTrue(m.importZip(stream(zip("", manifest("p1", "[\"arm64-v8a\"]", v1, "lic"), v1)), ABI, true).isOk());
        byte[] oldBin = readFile(new File(m.profileDir("p1"), DET_BIN));

        // 制造 persistActive 失败现场：active_profile.bak 占为非空目录，dst->bak rename 必然失败。
        File stubbornBak = new File(dir, FaceModelManager.ACTIVE_POINTER_FILE + ".bak");
        assertTrue(stubbornBak.mkdirs());
        assertTrue(new File(stubbornBak, "keep").createNewFile());

        Map<String, byte[]> v2 = defaultFiles("v2-different");
        FaceModelManager.Result r =
                m.importZip(stream(zip("", manifest("p1", "[\"arm64-v8a\"]", v2, "lic"), v2)), ABI, true);
        assertEquals(FaceModelManager.Status.ATOMIC_RENAME_FAILED, r.status);
        assertEquals("指针未改写，旧 profile 仍激活", "p1", m.activeProfileId());
        assertTrue("旧目录必须回滚就位", m.profileDir("p1").isDirectory());
        assertTrue("回滚后内容应为旧版本", java.util.Arrays.equals(oldBin,
                readFile(new File(m.profileDir("p1"), DET_BIN))));
        assertFalse("不得滞留 .bak_p1", new File(dir, ".bak_p1").exists());
    }}
