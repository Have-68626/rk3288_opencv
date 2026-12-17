package com.example.rk3288_opencv.assistant.lock;

import java.util.ArrayList;
import java.util.List;

/**
 * 认证能力自检（A4-1，设计规格 §6.2）：沿用 {@code AccelerationContract.h} 的
 * {@code requested / effective / evidence / reason} 声明范式。
 * <ul>
 *   <li>人脸：报 {@code available}（{@code ok}）或真实缺失原因码；</li>
 *   <li>常规/保底离线 PIN：如实报是否已配置信封；</li>
 *   <li>指纹 {@code /dev/sg0}：Phase 1 固定报 {@code build_disabled}，绝不假装可用。</li>
 * </ul>
 */
public final class AuthCapabilitySelfCheck {

    public static final String KEY_FACE = "face_unlock";
    public static final String KEY_REGULAR_PIN = "regular_pin";
    public static final String KEY_EMERGENCY_PIN = "emergency_pin";
    public static final String KEY_FINGERPRINT = "fingerprint";

    public static final String REASON_OK = "ok";
    public static final String REASON_BUILD_DISABLED = "build_disabled";
    public static final String REASON_MISSING_DEPENDENCY = "missing_dependency";

    private AuthCapabilitySelfCheck() {}

    public static final class Capability {
        public final String key;
        public final boolean requested;
        public final boolean effective;
        public final String reason;
        public final String evidence;

        public Capability(String key, boolean requested, boolean effective, String reason, String evidence) {
            this.key = key;
            this.requested = requested;
            this.effective = effective;
            this.reason = reason == null ? "" : reason;
            this.evidence = evidence == null ? "" : evidence;
        }
    }

    /** 指纹 /dev/sg0：Phase 1 构建固定禁用。 */
    public static Capability fingerprint() {
        return new Capability(KEY_FINGERPRINT, false, false, REASON_BUILD_DISABLED,
                "/dev/sg0 fingerprint not enabled in Phase 1 build");
    }

    public static Capability face(boolean available, String evidence) {
        String ev = (evidence == null || evidence.isEmpty())
                ? (available ? "CameraForegroundService+Engine" : "camera_pipeline_unavailable")
                : evidence;
        return new Capability(KEY_FACE, true, available,
                available ? REASON_OK : REASON_MISSING_DEPENDENCY, ev);
    }

    public static Capability regularPin(boolean configured) {
        return new Capability(KEY_REGULAR_PIN, true, configured,
                configured ? REASON_OK : REASON_MISSING_DEPENDENCY,
                configured ? "regular_pin_envelope:configured" : "regular_pin_envelope:not_configured");
    }

    public static Capability emergencyPin(boolean configured) {
        return new Capability(KEY_EMERGENCY_PIN, true, configured,
                configured ? REASON_OK : REASON_MISSING_DEPENDENCY,
                configured ? "emergency_pin_envelope:configured" : "emergency_pin_envelope:not_configured");
    }

    /** 汇总自检条目：人脸、常规 PIN、保底 PIN、指纹。 */
    public static List<Capability> check(boolean faceAvailable, String faceEvidence,
                                         boolean regularPinConfigured, boolean emergencyPinConfigured) {
        List<Capability> out = new ArrayList<Capability>(4);
        out.add(face(faceAvailable, faceEvidence));
        out.add(regularPin(regularPinConfigured));
        out.add(emergencyPin(emergencyPinConfigured));
        out.add(fingerprint());
        return out;
    }

    /** 与 C++ {@code formatSelfCheckLine} 同构的单行声明。 */
    public static String formatLine(Capability c) {
        if (c == null) {
            return "";
        }
        return "ACCEL_SELF_CHECK [path=" + c.key + "] key=" + c.key
                + " requested=" + (c.requested ? 1 : 0)
                + " effective=" + (c.effective ? 1 : 0)
                + " reason=" + c.reason
                + " evidence=" + c.evidence;
    }
}
