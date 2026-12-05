package com.example.rk3288_opencv;

import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;

import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Collections;
import java.util.List;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertTrue;

/**
 * Phase E2-3：注册表编解码器（从仓库门面抽出后）的直接回归。
 *
 * <p>仓库级的 {@code AndroidEnrollmentRepositoryTest} 继续作为端到端行为网；本类只钉住
 * 编解码器自身的格式判据与 sidecar 恢复顺序，避免这些契约在文件拆分后失去直接锚点。
 */
public class EnrollmentRegistryCodecTest {

    @Rule
    public TemporaryFolder tmp = new TemporaryFolder();

    private static final String SHA64 = String.join("", Collections.nCopies(64, "a"));

    private static String hex(String text) {
        StringBuilder sb = new StringBuilder();
        for (byte b : text.getBytes(StandardCharsets.UTF_8)) {
            sb.append(String.format("%02x", b & 0xFF));
        }
        return sb.toString();
    }

    private static String line(String userId) {
        return hex(userId) + " 1 2 3 " + SHA64 + " 4";
    }

    private File registry() {
        return new File(tmp.getRoot(), AndroidEnrollmentRepository.REGISTRY_FILE_NAME);
    }

    private static void write(File file, String text) throws Exception {
        Files.write(file.toPath(), text.getBytes(StandardCharsets.UTF_8));
    }

    @Test
    public void persistThenLoadRoundTripsCompleteFreg2() throws Exception {
        File dst = registry();
        List<AndroidEnrollmentRepository.Entry> entries =
                Collections.singletonList(new AndroidEnrollmentRepository.Entry(
                        "alice", 1, 2, 3L, SHA64, 4L));

        assertEquals(AndroidEnrollmentRepository.Status.OK,
                EnrollmentRegistryCodec.persist(dst, entries));

        EnrollmentRegistryCodec.Snapshot snap = EnrollmentRegistryCodec.load(dst);
        assertEquals(AndroidEnrollmentRepository.Status.OK, snap.status);
        assertEquals(2, snap.formatVersion);
        assertTrue(snap.complete);
        assertTrue(snap.authoritative);
        assertEquals(1, snap.entries.size());
        assertEquals("alice", snap.entries.get(0).userId);
    }

    @Test
    public void legacyFreg1MainFileIsReadableAndCompleteForCompatibility() throws Exception {
        File dst = registry();
        write(dst, "FREG1\n" + line("alice") + "\n");

        EnrollmentRegistryCodec.Snapshot snap = EnrollmentRegistryCodec.load(dst);
        assertEquals(AndroidEnrollmentRepository.Status.OK, snap.status);
        assertEquals(1, snap.formatVersion);
        assertTrue(snap.complete);
        assertTrue(snap.authoritative);
        assertEquals("alice", snap.entries.get(0).userId);
    }

    @Test
    public void missingMainPromotesCompleteFreg2TmpSidecar() throws Exception {
        File dst = registry();
        File sidecar = EnrollmentRegistryCodec.tmpFileFor(dst);
        write(sidecar, "FREG2\nCOUNT 1\n" + line("alice") + "\nEND 1\n");
        assertFalse(dst.exists());

        EnrollmentRegistryCodec.Snapshot snap = EnrollmentRegistryCodec.load(dst);
        assertEquals(AndroidEnrollmentRepository.Status.OK, snap.status);
        assertTrue(snap.complete);
        assertFalse(snap.authoritative);
        assertTrue("完整 FREG2 副本应在主文件缺失时提升就位", dst.isFile());
        assertEquals(1, snap.entries.size());
    }

    @Test
    public void legacyFreg1SidecarIsViewOnlyAndNeverPromoted() throws Exception {
        File dst = registry();
        File sidecar = EnrollmentRegistryCodec.backupFileFor(dst);
        write(sidecar, "FREG1\n" + line("alice") + "\n");

        EnrollmentRegistryCodec.Snapshot snap = EnrollmentRegistryCodec.load(dst);
        assertEquals(AndroidEnrollmentRepository.Status.OK, snap.status);
        assertFalse("旧版副本不得参与判重", snap.complete);
        assertFalse(snap.authoritative);
        assertFalse("旧版副本不得被提升为主文件", dst.exists());
        assertEquals(1, snap.entries.size());
    }

    @Test
    public void corruptHeaderIsReportedAsCorrupted() throws Exception {
        File dst = registry();
        write(dst, "NOT_A_REGISTRY\nanything\n");

        EnrollmentRegistryCodec.Snapshot snap = EnrollmentRegistryCodec.load(dst);
        assertEquals(AndroidEnrollmentRepository.Status.CORRUPTED, snap.status);
        assertTrue(snap.entries.isEmpty());
    }

    @Test
    public void truncatedFreg2KeepsParsableEntriesButIsNotComplete() throws Exception {
        File dst = registry();
        // COUNT 声明 2 条，实际只有 1 条：结构不完整，但可解析条目应保留供查看。
        write(dst, "FREG2\nCOUNT 2\n" + line("alice") + "\nEND 2\n");

        EnrollmentRegistryCodec.Snapshot snap = EnrollmentRegistryCodec.load(dst);
        assertEquals(AndroidEnrollmentRepository.Status.OK, snap.status);
        assertEquals(2, snap.formatVersion);
        assertFalse(snap.complete);
        assertFalse(snap.authoritative);
        assertEquals(1, snap.entries.size());
        assertNotNull(snap.message);
        assertTrue(snap.message.contains("不完整"));
    }
}
