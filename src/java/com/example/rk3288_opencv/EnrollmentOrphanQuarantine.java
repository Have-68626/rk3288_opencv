package com.example.rk3288_opencv;

import androidx.annotation.NonNull;

import java.io.File;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Set;

/**
 * 孤儿模板的扫描与旁置目标命名（Phase E2-3 从 {@link AndroidEnrollmentRepository} 抽出）。
 *
 * <p>本类只做**纯文件操作**：扫描 gallery 直属模板文件、计算恢复目录、选择不覆盖的唯一目标名。
 * 平台门禁、注册表权威性判断、锁与结果文案仍由 {@link AndroidEnrollmentRepository} 门面负责，
 * 因此抽出的只是文件系统细节，不改变任何对外语义。
 */
final class EnrollmentOrphanQuarantine {

    private EnrollmentOrphanQuarantine() {
    }

    /** 孤儿模板的旁置目录（与存储层的恢复目录命名保持一致）。 */
    @NonNull
    static File recoveryDir(@NonNull File scopeDir) {
        return new File(scopeDir, FeatureTemplateEncryptedStore.ORPHAN_RECOVERY_DIR_NAME);
    }

    /**
     * 扫描 scopeDir 的**直属普通文件**，返回模板文件名中未被 {@code referencedNames} 引用的项
     * （已排序）。子目录（含旁置目录）与非模板命名不计。
     */
    @NonNull
    static List<String> scan(@NonNull File scopeDir, @NonNull Set<String> referencedNames) {
        List<String> orphans = new ArrayList<>();
        File[] children = scopeDir.listFiles();
        if (children != null) {
            for (File f : children) {
                if (f.isFile()
                        && FeatureTemplateEncryptedStore.isTemplateFileName(f.getName())
                        && !referencedNames.contains(f.getName())) {
                    orphans.add(f.getName());
                }
            }
        }
        Collections.sort(orphans);
        return orphans;
    }

    /** 在恢复目录内为 {@code fileName} 选一个**当前不存在**的目标名（不覆盖既有恢复文件）。 */
    @NonNull
    static File uniqueTarget(@NonNull File recoveryDir, @NonNull String fileName) {
        File candidate = new File(recoveryDir, fileName);
        for (int seq = 1; candidate.exists(); seq++) {
            candidate = new File(recoveryDir, fileName + "-" + seq);
        }
        return candidate;
    }
}
