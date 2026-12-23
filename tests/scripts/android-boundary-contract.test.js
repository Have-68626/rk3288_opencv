const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const test = require('node:test');

const root = process.env.RK_REVIEW_ANDROID_ROOT || path.resolve(__dirname, '../..');
const read = file => fs.readFileSync(path.join(root, file), 'utf8');

test('网络媒体入口在主清单声明 INTERNET 普通权限', () => {
  const manifest = read('app/src/main/AndroidManifest.xml');
  assert.match(manifest, /<uses-permission\b[^>]*android:name="android\.permission\.INTERNET"/);
});

test('GMS 包探测只声明其所需的单包可见性', () => {
  const manifest = read('app/src/main/AndroidManifest.xml');
  assert.match(manifest, /<queries>\s*<package\s+android:name="com\.google\.android\.gms"\s*\/?>\s*<\/queries>/);
  assert.doesNotMatch(manifest, /android\.permission\.QUERY_ALL_PACKAGES/);
});

test('FileProvider 只暴露专用拍照缓存目录', () => {
  const xml = read('app/src/main/res/xml/file_paths.xml');
  const roots = [...xml.matchAll(/<(external-path|cache-path|files-path|root-path|external-files-path|external-cache-path)\b([^>]*)\/>/g)];
  assert.equal(roots.length, 1);
  assert.equal(roots[0][1], 'cache-path');
  assert.match(roots[0][2], /\bpath="captured_images\/"/);
});

// M4-5：targetSdk 34 下退后台持续相机采流必须声明 camera 型前台服务与对应权限，
// 否则 startForeground 抛 SecurityException / 采集被系统停止。
test('后台相机采集声明 FOREGROUND_SERVICE_CAMERA 且服务为 camera 型', () => {
  const manifest = read('app/src/main/AndroidManifest.xml');
  assert.match(manifest,
    /<uses-permission\b[^>]*android:name="android\.permission\.FOREGROUND_SERVICE_CAMERA"/);
  const service = [...manifest.matchAll(/<service\b[^>]*\/>/g)]
    .map(m => m[0])
    .find(node => node.includes('android:name=".CameraForegroundService"'));
  assert.ok(service, 'Manifest 必须声明 CameraForegroundService');
  assert.match(service, /android:foregroundServiceType="camera\|dataSync"/,
    'CameraForegroundService 必须同时声明 camera 与 dataSync 类型');
});

// A4-2：桌面助手高控设备锁（Device Owner + Lock Task + 无障碍防逃逸 + 3A 开机自启）。
test('助手设备锁声明开机自启权限与 DeviceAdminReceiver/AccessibilityService 且禁止 QUERY_ALL_PACKAGES', () => {
  const manifest = read('app/src/main/AndroidManifest.xml');
  assert.match(manifest,
    /<uses-permission\b[^>]*android:name="android\.permission\.RECEIVE_BOOT_COMPLETED"/);
  assert.doesNotMatch(manifest, /android\.permission\.QUERY_ALL_PACKAGES/);

  const receivers = [...manifest.matchAll(/<receiver\b[\s\S]*?<\/receiver>/g)].map(m => m[0]);
  const admin = receivers.find(n => n.includes('android:name=".assistant.lock.AssistantDeviceAdminReceiver"'));
  assert.ok(admin, 'Manifest 必须声明 AssistantDeviceAdminReceiver');
  assert.match(admin, /android:permission="android\.permission\.BIND_DEVICE_ADMIN"/);
  assert.match(admin, /android\.app\.action\.DEVICE_ADMIN_ENABLED/);
  assert.match(admin, /android:name="android\.app\.device_admin"[\s\S]*?android:resource="@xml\/assistant_device_admin"/);
  const adminXml = read('app/src/main/res/xml/assistant_device_admin.xml');
  assert.match(adminXml, /<device-admin\b/);

  const boot = receivers.find(n => n.includes('android:name=".assistant.lock.AssistantBootReceiver"'));
  assert.ok(boot, 'Manifest 必须声明 AssistantBootReceiver');
  assert.match(boot, /android\.intent\.action\.BOOT_COMPLETED/);

  // 必须按完整 <service> 节点提取：自闭合的（如 CameraForegroundService）止于自身 "/>"，
  // 带子节点的止于自身 "</service>"；不能用非贪婪 [\s\S]*?/> 截断，否则会在子节点
  // <action ... /> 的 "/>" 处提前结束，把后续 <meta-data> 漏出服务块。
  const services = [...manifest.matchAll(/<service\b[^>]*?(?:\/>|>[\s\S]*?<\/service>)/g)].map(m => m[0]);
  const a11y = services.find(n => n.includes('android:name=".assistant.lock.AssistantLockAccessibilityService"'));
  assert.ok(a11y, 'Manifest 必须声明 AssistantLockAccessibilityService');
  assert.match(a11y, /android:permission="android\.permission\.BIND_ACCESSIBILITY_SERVICE"/);
  // 无障碍动作与配置 meta-data 都必须落在该服务块内部，挪到其他 service/receiver/application
  // 下不能算数（全文匹配会漏检这类错位）。
  assert.match(a11y, /android\.accessibilityservice\.AccessibilityService/);
  assert.match(a11y, /android:name="android\.accessibilityservice"[\s\S]*?android:resource="@xml\/assistant_accessibility_config"/);
  const a11yXml = read('app/src/main/res/xml/assistant_accessibility_config.xml');
  assert.match(a11yXml, /<accessibility-service\b/);
  assert.match(a11yXml, /android:accessibilityEventTypes="typeWindowStateChanged"/);
});

test('运行时 EXIT_KIOSK 采用动态注册，不在 Manifest 暴露静态导出接收器', () => {
  const manifest = read('app/src/main/AndroidManifest.xml');
  assert.doesNotMatch(manifest, /AssistantExitKioskReceiver/);
  assert.doesNotMatch(manifest, /com\.example\.rk3288_opencv\.assistant\.action\.EXIT_KIOSK/);
});
