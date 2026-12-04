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
/** native 激活与状态回报域（Task 2.3 拆分；用例自 FaceModelManagerTest 原样迁入）。 */
public class ModelActivationBridgeTest extends FaceModelManagerTestBase {


    @Test
    public void nativeUnavailableIsTreatedAsSelfCheckFailure() throws Exception {
        FaceModelManager.NativeRuntime throwing = new FaceModelManager.NativeRuntime() {
            @Override
            public String loadProfile(String manifestJson, String currentAbi) {
                throw new UnsatisfiedLinkError("no native-lib");
            }

            @Override
            public String getRuntimeStatus() {
                throw new UnsatisfiedLinkError("no native-lib");
            }
        };
        FaceModelManager m = new FaceModelManager(tmp.newFolder(), throwing);
        Map<String, byte[]> files = defaultFiles("v1");
        String manifest = manifest("p1", "[\"arm64-v8a\"]", files, "lic");
        FaceModelManager.Result r = m.importZip(stream(zip("", manifest, files)), ABI, true);
        assertEquals(FaceModelManager.Status.NATIVE_CHECK_FAILED, r.status);
        // status() 在 native 不可用时也必须能返回，而不是崩溃。
        assertTrue(m.status().isNotImported());
    }

    /** P1-2：loadProfile 只回 ok 而无 validated 时，不得视为校验通过。 */
    @Test
    public void loadProfileOkButNotValidatedFailsNativeGate() throws Exception {
        FakeRuntime rt = new FakeRuntime();
        rt.validated = false;
        File dir = tmp.newFolder();
        FaceModelManager m = new FaceModelManager(dir, rt);
        Map<String, byte[]> files = defaultFiles("v1");
        String manifest = manifest("p1", "[\"arm64-v8a\"]", files, "lic");
        FaceModelManager.Result r = m.importZip(stream(zip("", manifest, files)), ABI, true);
        assertEquals("仅 ok 而无 validated 不得视为校验通过",
                FaceModelManager.Status.NATIVE_CHECK_FAILED, r.status);
        assertFalse("校验失败不得落盘 profile 目录", m.profileDir("p1").exists());
        assertNoTempArtifacts(dir);
    }

    /**
     * P1-2 核心：manifest 已校验/暂存（profileValidated=true）但实时管线未生效
     * （effective=false，如 Engine 未创建 reason=pending）——status 必须区分「已校验」与「已加载生效」，
     * 绝不把仅校验暂存误报为就绪生效。
     */
    @Test
    public void validatedButPipelineNotEffectiveIsDistinguishedFromActive() throws Exception {
        FaceModelManager.NativeRuntime rt = new FaceModelManager.NativeRuntime() {
            @Override
            public String loadProfile(String manifestJson, String currentAbi) {
                return "{\"ok\":true,\"validated\":true,\"staged\":true,\"effective\":false}";
            }

            @Override
            public String getRuntimeStatus() {
                return "{\"ok\":true,\"profileValidated\":true,\"effective\":false,"
                        + "\"reason\":\"pending\",\"embeddingDim\":512}";
            }

            @Override
            public String activateRuntime(String manifestJson, String baseDir, String currentAbi,
                                          String galleryDir) {
                // Engine 尚未创建：pending（ok=true/effective=false），导入本身应成功。
                return "{\"ok\":true,\"pending\":true,\"effective\":false,\"reason\":\"pending\"}";
            }
        };
        FaceModelManager m = new FaceModelManager(tmp.newFolder(), rt);
        Map<String, byte[]> files = defaultFiles("v1");
        String manifest = manifest("p1", "[\"arm64-v8a\"]", files, "lic");
        FaceModelManager.Result r = m.importZip(stream(zip("", manifest, files)), ABI, true);
        assertTrue("校验/落盘成功仍应导入成功（激活为 best-effort）", r.isOk());
        FaceRuntimeStatus st = m.status();
        assertTrue("manifest 已校验/暂存", st.nativeProfileValidated);
        assertFalse("仅校验暂存不得判为已加载生效", st.nativeProfileActive);
    }

    // ---------- ⑨ 切换 profile ----------

    @Test
    public void activateSwitchesCurrentProfile() throws Exception {
        FakeRuntime rt = new FakeRuntime();
        FaceModelManager m = manager(rt);
        Map<String, byte[]> a = defaultFiles("A");
        Map<String, byte[]> b = defaultFiles("B");
        assertTrue(m.importZip(stream(zip("", manifest("pA", "[\"arm64-v8a\"]", a, "lic"), a)), ABI, true).isOk());
        assertTrue(m.importZip(stream(zip("", manifest("pB", "[\"arm64-v8a\"]", b, "lic"), b)), ABI, true).isOk());
        assertEquals("最后导入者成为当前", "pB", m.activeProfileId());
        assertEquals(2, m.listProfiles().size());
        assertEquals(2, m.status().importedProfileCount);

        FaceModelManager.Result r = m.activate("pA", ABI, true);
        assertTrue(r.message, r.isOk());
        assertEquals("pA", m.activeProfileId());
        assertEquals("pA", m.status().profileId);
    }

    @Test
    public void failedActivateKeepsPreviousProfile() throws Exception {
        FakeRuntime rt = new FakeRuntime();
        FaceModelManager m = manager(rt);
        Map<String, byte[]> a = defaultFiles("A");
        Map<String, byte[]> b = defaultFiles("B");
        assertTrue(m.importZip(stream(zip("", manifest("pA", "[\"arm64-v8a\"]", a, "lic"), a)), ABI, true).isOk());
        assertTrue(m.importZip(stream(zip("", manifest("pB", "[\"arm64-v8a\"]", b, "lic"), b)), ABI, true).isOk());
        assertEquals("pB", m.activeProfileId());

        rt.ok = false;
        FaceModelManager.Result r = m.activate("pA", ABI, true);
        assertEquals(FaceModelManager.Status.NATIVE_CHECK_FAILED, r.status);
        assertEquals("切换失败必须保留原配置", "pB", m.activeProfileId());
    }

    @Test
    public void activateUnknownOrUnacceptedProfileIsRejected() throws Exception {
        FakeRuntime rt = new FakeRuntime();
        FaceModelManager m = manager(rt);
        assertEquals(FaceModelManager.Status.PROFILE_NOT_FOUND, m.activate("nope", ABI, true).status);
        assertEquals(FaceModelManager.Status.LICENSE_NOT_ACCEPTED, m.activate("nope", ABI, false).status);
        assertEquals(FaceModelManager.Status.INVALID_ARGUMENT, m.activate("../x", ABI, true).status);
    }

    // ---------- ⑪ 状态 ----------

    @Test
    public void statusReportsErrorWhenActiveDirDeleted() throws Exception {
        FakeRuntime rt = new FakeRuntime();
        FaceModelManager m = manager(rt);
        Map<String, byte[]> files = defaultFiles("v1");
        assertTrue(m.importZip(stream(zip("", manifest("p1", "[\"arm64-v8a\"]", files, "lic"), files)), ABI, true).isOk());

        deleteRecursively(m.profileDir("p1"));
        FaceRuntimeStatus st = m.status();
        assertEquals(FaceRuntimeStatus.State.ERROR, st.state);
        assertEquals("不可用", st.sourceLabel());
        assertTrue(st.message.contains("p1"));
    }

    // ---------- ⑫ 第二波 #2：激活失败不丢旧配置、不谎报成功 ----------

    /** 第二波 #2：切换时 activateRuntime 失败 -> 指针回滚/不变、旧配置保留、返回失败。 */
    @Test
    public void activateRuntimeFailureKeepsPreviousProfileAndReportsFailure() throws Exception {
        FakeRuntime rt = new FakeRuntime();
        FaceModelManager m = manager(rt);
        Map<String, byte[]> a = defaultFiles("A");
        Map<String, byte[]> b = defaultFiles("B");
        assertTrue(m.importZip(stream(zip("", manifest("pA", "[\"arm64-v8a\"]", a, "lic"), a)), ABI, true).isOk());
        assertTrue(m.importZip(stream(zip("", manifest("pB", "[\"arm64-v8a\"]", b, "lic"), b)), ABI, true).isOk());
        assertEquals("pB", m.activeProfileId());

        // 切换 pA 时 native reload 失败。
        rt.activateOk = false;
        rt.activateReason = "missing_model";
        FaceModelManager.Result r = m.activate("pA", ABI, true);
        assertEquals(FaceModelManager.Status.RUNTIME_ACTIVATE_FAILED, r.status);
        assertFalse("激活失败不得报成功", r.isOk());
        assertEquals("激活失败必须保留原激活 profile", "pB", m.activeProfileId());
        assertEquals("旧配置应继续就绪", "pB", m.status().profileId);
        assertTrue(m.status().isReady());
    }

    // ---------- ⑮ 第三波审查 #3：statusSnapshot() 无锁读缓存 ----------

    /**
     * 第三波 #3：{@code statusSnapshot()} 不加目录锁、纯读缓存；首帧无缓存返回「加载中」占位
     * （#3-Low-1：专用 LOADING 态，不得被当作「未导入」），后台 {@code status()} 刷新后快照应反映最新状态。
     */
    @Test
    public void statusSnapshotIsLockFreeCacheWithLoadingPlaceholder() throws Exception {
        FakeRuntime rt = new FakeRuntime();
        File dir = tmp.newFolder();
        FaceModelManager m = new FaceModelManager(dir, rt);
        Map<String, byte[]> files = defaultFiles("v1");
        assertTrue(m.importZip(stream(zip("", manifest("p1", "[\"arm64-v8a\"]", files, "lic"), files)), ABI, true).isOk());

        // 首次读取：尚无后台快照 -> 加载中占位（绝不触发文件 IO/加锁）。
        FaceRuntimeStatus snap0 = m.statusSnapshot();
        assertNotNull(snap0);
        assertFalse("首帧占位不得报就绪", snap0.isReady());
        // #3-Low-1：占位必须是 LOADING（而非 NOT_IMPORTED），否则冷启动会误显「模型来源=未导入」。
        assertTrue("首帧占位应为加载中态", snap0.isLoading());
        assertEquals(FaceRuntimeStatus.State.LOADING, snap0.state);
        assertFalse("加载中不得被当作未导入", snap0.isNotImported());
        assertFalse("加载中不得被判为用户已导入", snap0.isUserImported());
        assertEquals("加载中", snap0.sourceLabel());
        assertTrue("占位文案应提示正在加载", snap0.message.contains("加载"));

        // 后台刷新（status() 写快照）后，快照反映最新状态。
        FaceRuntimeStatus fresh = m.status();
        assertTrue(fresh.isReady());
        FaceRuntimeStatus snap1 = m.statusSnapshot();
        assertTrue("快照应反映上次 status() 结果", snap1.isReady());
        assertEquals("p1", snap1.profileId);
    }

    @Test
    public void activateRebindsRuntimeToProfileDir() throws Exception {
        RecordingRuntime rt = new RecordingRuntime();
        FaceModelManager m = new FaceModelManager(tmp.newFolder(), rt);
        Map<String, byte[]> files = defaultFiles("v1");
        String manifest = manifest("p1", "[\"arm64-v8a\"]", files, "lic");
        assertTrue(m.importZip(stream(zip("", manifest, files)), ABI, true).isOk());
        FaceModelManager.Result r = m.activate("p1", ABI, true);
        assertTrue(r.message, r.isOk());
        assertEquals("切换成功后必须重绑实时管线一次", 2, rt.activateCalls);
        assertEquals(m.profileDir("p1").getAbsolutePath(), rt.lastBaseDir);
    }

    @Test
    public void successReturnsRuntimeStatusReady() throws Exception {
        FakeRuntime rt = new FakeRuntime();
        FaceModelManager m = manager(rt);
        Map<String, byte[]> files = defaultFiles("v1");
        FaceModelManager.Result r =
                m.importZip(stream(zip("", manifest("p1", "[\"arm64-v8a\"]", files, "lic"), files)), ABI, true);
        assertTrue(r.isOk());
        assertTrue(r.runtimeStatus.isReady());
        assertNotNull(r.runtimeStatus.profileId);
    }}
