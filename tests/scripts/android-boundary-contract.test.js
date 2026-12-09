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
