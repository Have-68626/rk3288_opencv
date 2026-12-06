"use strict";

// 阻断属性契约：check_native_lib_compile / build_rk3288_cli 一旦转正为门禁，
// 不允许被静默加回 continue-on-error；失败可见化步骤必须能在 failure() 下运行。
// 现有 workflow-annotation-titles.test.js 只守注解 title，不守这些成败语义。

const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const test = require("node:test");

const REPO_ROOT = path.resolve(__dirname, "..", "..");
const CI_YML = path.join(REPO_ROOT, ".github", "workflows", "ci.yml");

const BLOCKING_IDS = ["check_native_lib_compile", "build_rk3288_cli", "raii_scan", "layer_deps_scan"];

function collectSteps(text) {
  const steps = [];
  let current = null;
  for (const line of String(text).split(/\r?\n/)) {
    if (/^ {6}- name:/.test(line)) {
      if (current) steps.push(current);
      current = { name: line.replace(/^ {6}- name:\s*/, ""), lines: [line] };
    } else if (current) {
      current.lines.push(line);
    }
  }
  if (current) steps.push(current);
  return steps;
}

function stepId(step) {
  const m = step.lines.join("\n").match(/^\s*id:\s*([A-Za-z0-9_-]+)\s*$/m);
  return m ? m[1] : null;
}

function auditBlocking(text) {
  const problems = [];
  const steps = collectSteps(text);
  const ids = new Set(steps.map(stepId).filter(Boolean));
  for (const id of BLOCKING_IDS) {
    if (!ids.has(id)) problems.push(`${id}: 门禁 step 不存在（id 被改名或删除）`);
  }
  const warnNames = [
    "Warn if JNI sources failed",
    "Warn if rk3288_cli failed",
    "RAII scan failed",
    "Warn if layer dependency scan failed",
  ];
  for (const name of warnNames) {
    if (!steps.some((s) => s.name.includes(name))) {
      problems.push(`${name}: 失败可见化步骤不存在（被改名或删除）`);
    }
  }
  for (const step of steps) {
    const id = stepId(step);
    const body = step.lines.join("\n");
    if (id && BLOCKING_IDS.includes(id) && /^\s*continue-on-error:\s*true\s*$/m.test(body)) {
      problems.push(`${id}: 不得设置 continue-on-error: true（已转正为门禁）`);
    }
    if (/Warn if JNI sources failed/.test(step.name) && !/^\s*if:.*failure\(\)/m.test(body)) {
      problems.push("JNI 失败可见化步骤缺少 failure() 条件");
    }
    if (/Warn if rk3288_cli failed/.test(step.name) && !/^\s*if:.*failure\(\)/m.test(body)) {
      problems.push("rk3288_cli 失败可见化步骤缺少 failure() 条件");
    }
    if (/RAII scan failed/.test(step.name) && !/^\s*if:.*failure\(\)/m.test(body)) {
      problems.push("RAII 失败可见化步骤缺少 failure() 条件");
    }
    if (/Warn if layer dependency scan failed/.test(step.name) && !/^\s*if:.*failure\(\)/m.test(body)) {
      problems.push("层依赖失败可见化步骤缺少 failure() 条件");
    }
  }
  const jni = steps.find((s) => stepId(s) === "check_native_lib_compile");
  if (jni && !/vars\.JNI_CHECK_ALLOW_SKIP/.test(jni.lines.join("\n"))) {
    problems.push("check_native_lib_compile 缺少 vars.JNI_CHECK_ALLOW_SKIP 逃生门接线");
  }
  const e2e = steps.find((s) => s.name === "Test (E2E)");
  if (e2e && /^\s*continue-on-error:\s*true\s*$/m.test(e2e.lines.join("\n"))) {
    problems.push("Test (E2E): Web E2E 已转阻断，不得设置 continue-on-error: true");
  }
  return problems;
}

test("阻断属性：门禁 step 不得有 continue-on-error，失败可见化必须 failure()", () => {
  const text = fs.readFileSync(CI_YML, "utf8");
  assert.deepEqual(auditBlocking(text), []);
});

test("阻断属性：加回 continue-on-error 必须被测试抓住", () => {
  const fixture = `
      - name: Compile-check JNI sources (all 11) (blocking)
        id: check_native_lib_compile
        env:
          JNI_CHECK_ALLOW_SKIP: \${{ vars.JNI_CHECK_ALLOW_SKIP }}
        continue-on-error: true
        run: echo ok
      - name: Warn if JNI sources failed to compile
        if: failure() && steps.check_native_lib_compile.outcome == 'failure'
        run: echo warn
`;
  assert.match(auditBlocking(fixture).join("\n"), /continue-on-error/);
});

test("阻断属性：删掉失败可见化的 failure() 必须被测试抓住", () => {
  const fixture = `
      - name: Compile-check JNI sources (all 11) (blocking)
        id: check_native_lib_compile
        env:
          JNI_CHECK_ALLOW_SKIP: \${{ vars.JNI_CHECK_ALLOW_SKIP }}
        run: echo ok
      - name: Warn if JNI sources failed to compile
        if: steps.check_native_lib_compile.outcome == 'failure'
        run: echo warn
      - name: Compile rk3288_cli (blocking)
        id: build_rk3288_cli
        run: echo ok
      - name: Warn if rk3288_cli failed
        if: failure()
        run: echo warn
`;
  assert.match(auditBlocking(fixture).join("\n"), /缺少 failure/);
});

test("阻断属性：门禁 id 或可见化步骤被改名必须被测试抓住", () => {
  const fixture = `
      - name: Compile-check JNI sources (renamed)
        id: check_native_lib_compile_v2
        run: echo ok
      - name: Warn if JNI sources failed to compile
        if: failure()
        run: echo warn
      - name: Compile rk3288_cli (blocking)
        id: build_rk3288_cli
        run: echo ok
`;
  const problems = auditBlocking(fixture).join("\n");
  assert.match(problems, /check_native_lib_compile: 门禁 step 不存在/);
  assert.match(problems, /Warn if rk3288_cli failed: 失败可见化步骤不存在/);
});

test("阻断属性：RAII 转阻断后加回 continue-on-error 必须被抓住", () => {
  const fixture = `
      - name: RAII lexical scan (blocking)
        id: raii_scan
        continue-on-error: true
        run: echo ok
      - name: Warn if RAII scan failed (visible)
        if: failure() && steps.raii_scan.outcome == 'failure'
        run: echo warn
`;
  assert.match(auditBlocking(fixture).join("\n"), /raii_scan: 不得设置 continue-on-error/);
});

test("阻断属性：RAII 可见化缺少 failure() 必须被抓住", () => {
  const fixture = `
      - name: RAII lexical scan (blocking)
        id: raii_scan
        run: echo ok
      - name: Warn if RAII scan failed (visible)
        if: steps.raii_scan.outcome == 'failure'
        run: echo warn
`;
  assert.match(auditBlocking(fixture).join("\n"), /RAII 失败可见化步骤缺少 failure/);
});

test("阻断属性：Web E2E 转阻断后加回 continue-on-error 必须被抓住", () => {
  const fixture = `
      - name: Test (E2E)
        continue-on-error: true
        run: echo ok
`;
  assert.match(auditBlocking(fixture).join("\n"), /Web E2E 已转阻断/);
});

test("阻断属性：层依赖门禁加回 continue-on-error 必须被抓住", () => {
  const fixture = `
      - name: Layer dependency scan (blocking)
        id: layer_deps_scan
        continue-on-error: true
        run: echo ok
      - name: Warn if layer dependency scan failed (visible)
        if: failure() && steps.layer_deps_scan.outcome == 'failure'
        run: echo warn
`;
  assert.match(auditBlocking(fixture).join("\n"), /layer_deps_scan: 不得设置 continue-on-error/);
});

test("阻断属性：层依赖可见化缺少 failure() 必须被抓住", () => {
  const fixture = `
      - name: Layer dependency scan (blocking)
        id: layer_deps_scan
        run: echo ok
      - name: Warn if layer dependency scan failed (visible)
        if: steps.layer_deps_scan.outcome == 'failure'
        run: echo warn
`;
  assert.match(auditBlocking(fixture).join("\n"), /层依赖失败可见化步骤缺少 failure/);
});

// 日志旁路扫描当前为**非阻断观测**：可见化步骤必须只依赖 outcome，不能用 failure()
// （continue-on-error 下 failure() 恒假，会让失败静默消失）。
function auditLogBypass(text) {
  const problems = [];
  const steps = collectSteps(text);
  const scan = steps.find((s) => stepId(s) === "log_bypass_scan");
  if (!scan) {
    problems.push("log_bypass_scan: 日志旁路扫描 step 不存在（id 被改名或删除）");
    return problems;
  }
  const warn = steps.find((s) => s.name.includes("Warn if log bypass scan failed"));
  if (!warn) {
    problems.push("Warn if log bypass scan failed: 失败可见化步骤不存在（被改名或删除）");
    return problems;
  }
  const warnBody = warn.lines.join("\n");
  if (!/^\s*if:.*steps\.log_bypass_scan\.outcome\s*==\s*'failure'/m.test(warnBody)) {
    problems.push("日志旁路失败可见化步骤未消费 steps.log_bypass_scan.outcome == 'failure'");
  }
  const warnIf = warnBody.split("\n").find((line) => /^\s*if:/.test(line)) || "";
  if (/failure\(\)/.test(warnIf)) {
    problems.push("日志旁路非阻断步骤不得用 failure()（conclusion 恒为 success）");
  }
  return problems;
}

test("日志旁路：非阻断 step 存在且可见化只依赖 outcome", () => {
  const text = fs.readFileSync(CI_YML, "utf8");
  assert.deepEqual(auditLogBypass(text), []);
});

test("日志旁路：扫描 step 被删除必须被测试抓住", () => {
  const fixture = `
      - name: Warn if log bypass scan failed (visible, non-blocking)
        if: steps.log_bypass_scan.outcome == 'failure'
        run: echo warn
`;
  assert.match(auditLogBypass(fixture).join("\n"), /log_bypass_scan: 日志旁路扫描 step 不存在/);
});

test("日志旁路：可见化误用 failure() 必须被测试抓住", () => {
  const fixture = `
      - name: Log bypass scan (non-blocking)
        id: log_bypass_scan
        continue-on-error: true
        run: echo ok
      - name: Warn if log bypass scan failed (visible, non-blocking)
        if: failure() && steps.log_bypass_scan.outcome == 'failure'
        run: echo warn
`;
  assert.match(auditLogBypass(fixture).join("\n"), /不得用 failure/);
});
