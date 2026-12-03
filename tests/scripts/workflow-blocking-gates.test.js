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

const BLOCKING_IDS = ["check_native_lib_compile", "build_rk3288_cli"];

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
  const warnNames = ["Warn if JNI sources failed", "Warn if rk3288_cli failed", "RAII scan failed"];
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
    // 非阻断步骤的 conclusion 恒为 success，必须只依赖 outcome；failure() 会让它恒假。
    if (id === "raii_scan" && /^\s*continue-on-error:\s*true\s*$/m.test(body)) {
      const warn = steps.find((s) => /RAII scan failed/.test(s.name));
      if (warn) {
        const warnBody = warn.lines.join("\n");
        const warnIf = (warnBody.split("\n").find((line) => /^\s*if:/.test(line)) || "");
        if (!/^\s*if:.*steps\.raii_scan\.outcome\s*==\s*'failure'/m.test(warnBody)) {
          problems.push("RAII 失败可见化必须只依赖 steps.raii_scan.outcome");
        }
        if (/failure\(\)/.test(warnIf)) {
          problems.push("RAII 非阻断步骤不得用 failure()（conclusion 恒为 success）");
        }
      }
    }
  }
  const jni = steps.find((s) => stepId(s) === "check_native_lib_compile");
  if (jni && !/vars\.JNI_CHECK_ALLOW_SKIP/.test(jni.lines.join("\n"))) {
    problems.push("check_native_lib_compile 缺少 vars.JNI_CHECK_ALLOW_SKIP 逃生门接线");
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

test("阻断属性：RAII 非阻断步骤的可见化不得依赖 failure()", () => {
  const fixture = `
      - name: RAII lexical scan (non-blocking)
        id: raii_scan
        continue-on-error: true
        run: echo ok
      - name: Warn if RAII scan failed (visible, non-blocking)
        if: failure() && steps.raii_scan.outcome == 'failure'
        run: echo warn
`;
  assert.match(auditBlocking(fixture).join("\n"), /RAII 非阻断步骤不得用 failure/);
});
