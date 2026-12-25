// A5-1：桌面助手管理页（#/assistant）单测。
//
// 环境：node（本仓未装 jsdom），沿用 PersonsPage.test.tsx 的「最小 DOM + createRoot +
// 模块 mock」范式。antd 组件以探针替换并记录 props，交互通过探针回调驱动。
//
// 被钉住的语义（对应任务卡 A5-1 验收）：
//   ① 渲染三节点在线状态卡片（laptop / node_a / node_b）；
//   ② 新增与勾选待办分别调用 POST / PATCH /api/v1/assistant/todos 并刷新列表；
//   ③ 触发 PIN 轮换后立即清空输入框，且页面任何位置不回显明文；
//   ④ 签发 L0/L1 Token 与吊销 Token 交互调用对应 API；
//   ⑤ W3-2：策略严格校验、写操作防连点、删除失败独立文案、PIN 不 trim 按字节校验、
//      签发明文可手动/刷新清除。
import { act } from 'react'
import { createRoot, type Root } from 'react-dom/client'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'

import zhCN from '../../i18n/zh-CN'
import { defaultPrefs } from '../../state/prefs'
import type {
  AssistantNodeStatus,
  AssistantPolicy,
  AssistantTodo,
  AssistantTokenInfo,
} from '../AssistantApi'

const h = vi.hoisted(() => ({
  listAssistantNodes: vi.fn(),
  listAssistantTodos: vi.fn(),
  createAssistantTodo: vi.fn(),
  patchAssistantTodo: vi.fn(),
  deleteAssistantTodo: vi.fn(),
  getAssistantPolicy: vi.fn(),
  updateAssistantPolicy: vi.fn(),
  rotateAssistantPin: vi.fn(),
  listAssistantTokens: vi.fn(),
  issueAssistantToken: vi.fn(),
  revokeAssistantToken: vi.fn(),
  messageSuccess: vi.fn(),
  messageError: vi.fn(),
  messageWarning: vi.fn(),
  buttons: [] as Array<Record<string, unknown>>,
  inputs: [] as Array<Record<string, unknown>>,
  cards: [] as Array<Record<string, unknown>>,
  checkboxes: [] as Array<Record<string, unknown>>,
  tags: [] as Array<Record<string, unknown>>,
  alerts: [] as Array<Record<string, unknown>>,
}))

vi.mock('../AssistantApi', () => ({
  listAssistantNodes: h.listAssistantNodes,
  listAssistantTodos: h.listAssistantTodos,
  createAssistantTodo: h.createAssistantTodo,
  patchAssistantTodo: h.patchAssistantTodo,
  deleteAssistantTodo: h.deleteAssistantTodo,
  getAssistantPolicy: h.getAssistantPolicy,
  updateAssistantPolicy: h.updateAssistantPolicy,
  rotateAssistantPin: h.rotateAssistantPin,
  listAssistantTokens: h.listAssistantTokens,
  issueAssistantToken: h.issueAssistantToken,
  revokeAssistantToken: h.revokeAssistantToken,
}))

vi.mock('../../state/AppStore', () => ({ useAppStore: () => ({ prefs: defaultPrefs }) }))

vi.mock('@ant-design/icons', () => ({
  DeleteOutlined: () => null,
  PlusOutlined: () => null,
  ReloadOutlined: () => null,
  SafetyCertificateOutlined: () => null,
  KeyOutlined: () => null,
}))

vi.mock('antd', async () => {
  const React = await import('react')
  type AnyProps = Record<string, unknown>
  const pass = ({ children }: { children?: unknown }) =>
    React.createElement(React.Fragment, null, children as never)
  const Button = (props: AnyProps) => {
    h.buttons.push(props)
    return React.createElement(
      'button',
      { onClick: props.onClick as never, disabled: Boolean(props.disabled) },
      typeof props.children === 'string' ? props.children : null,
    )
  }
  const Card = (props: AnyProps) => {
    h.cards.push(props)
    // 真实 antd Card 会渲染 extra（刷新类按钮都挂在这里），探针必须同样透传，
    // 否则 extra 内的按钮不会被记录/触发。
    return React.createElement(
      React.Fragment,
      null,
      props.title as never,
      props.extra as never,
      props.children as never,
    )
  }
  const Input = (props: AnyProps) => {
    h.inputs.push(props)
    return null
  }
  const Checkbox = (props: AnyProps) => {
    h.checkboxes.push(props)
    return null
  }
  const Tag = (props: AnyProps) => {
    h.tags.push(props)
    return React.createElement(
      'span',
      null,
      typeof props.children === 'string' ? props.children : null,
    )
  }
  return {
    Alert: (props: AnyProps) => {
      h.alerts.push(props)
      // 同时渲染 message 与 description：Token 明文显示/清除应可作为真实文本观察，
      // 而不只存在于 props 探针里（不改 props 记录，既有 JSON.stringify 断言仍成立）。
      return React.createElement(
        'div',
        null,
        `${String(props.message ?? '')}${String(props.description ?? '')}`,
      )
    },
    Button,
    Card,
    Checkbox,
    Input,
    Space: pass,
    Spin: () => null,
    Tag,
    Typography: { Text: pass, Title: pass, Paragraph: pass },
    message: {
      success: h.messageSuccess,
      error: h.messageError,
      warning: h.messageWarning,
    },
  }
})

import { AssistantPage } from '../AssistantPage'

const nodes: AssistantNodeStatus[] = [
  { node_id: 'laptop', connected: true, handshake_complete: true, last_tx_seq: 5, last_rx_seq: 4 },
  { node_id: 'node_a', connected: true, handshake_complete: true, last_tx_seq: 3, last_rx_seq: 2 },
  { node_id: 'node_b', connected: false, handshake_complete: false, last_tx_seq: 0, last_rx_seq: 0 },
]

const policy: AssistantPolicy = {
  authorizedUserIds: ['owner'],
  publicLockCardTypes: ['weather', 'holiday', 'almanac'],
  mirrorWhitelistPackages: ['ph.spacedesk.beta'],
  autoLockIdleSec: 300,
  faceLockThreshold: 0.85,
}

const todos: AssistantTodo[] = [
  {
    todo_id: 'todo-1',
    title: '完成文档复核',
    note: '',
    completed: false,
    deleted: false,
    doc_rev: 1,
    last_writer: 'laptop',
    is_conflict_copy: false,
  },
]

const tokens: AssistantTokenInfo[] = [
  { token_id: 'tok-1', scope: 'l0_read', label: 'browser', revoked: false },
]

function ok<T>(data: T) {
  return { ok: true as const, data }
}

function installMinimalDom() {
  const noop = () => {}
  const textNode = (text = '') => ({
    nodeType: 3,
    textContent: text,
    appendChild: noop,
    removeChild: noop,
    setAttribute: noop,
    addEventListener: noop,
    removeEventListener: noop,
  })
  const element = (): Record<string, unknown> => ({
    nodeType: 1,
    tagName: 'DIV',
    namespaceURI: 'http://www.w3.org/1999/xhtml',
    style: {},
    appendChild: noop,
    removeChild: noop,
    insertBefore: noop,
    setAttribute: noop,
    removeAttribute: noop,
    addEventListener: noop,
    removeEventListener: noop,
  })
  const documentObj = {
    addEventListener: noop,
    removeEventListener: noop,
    createElement: element,
    createTextNode: textNode,
    createComment: textNode,
    querySelector: () => null,
  }
  const g = globalThis as unknown as Record<string, unknown>
  g.document = documentObj
  g.window = globalThis
  g.IS_REACT_ACT_ENVIRONMENT = true
  g.HTMLIFrameElement = class HTMLIFrameElement {}
  return {
    makeContainer: () => ({
      ...element(),
      ownerDocument: documentObj,
    }),
  }
}

function cleanupGlobals() {
  const g = globalThis as unknown as Record<string, unknown>
  for (const k of ['document', 'window', 'IS_REACT_ACT_ENVIRONMENT', 'HTMLIFrameElement']) {
    delete g[k]
  }
}

let root: Root | null = null

async function mount() {
  const env = installMinimalDom()
  const container = createRoot(env.makeContainer() as unknown as Element)
  root = container
  await act(async () => {
    container.render(<AssistantPage />)
  })
  // 冲刷初始 Promise.all 加载与随后渲染。
  await act(async () => {})
  await act(async () => {})
}

function buttonByText(text: string) {
  const matched = h.buttons.filter((b) => String(b.children ?? '').includes(text))
  expect(matched.length, `找不到按钮: ${text}`).toBeGreaterThan(0)
  // 输入变更会重渲染：取最新一次渲染的按钮，其闭包持有最新输入值。
  return matched.at(-1) as {
    onClick?: () => unknown
    disabled?: boolean
    loading?: boolean
    'aria-label'?: string
  }
}

// 按 addonBefore 标签定位策略输入框；取最新渲染快照以反映当前 value/status。
function inputByAddon(label: string) {
  const matched = h.inputs.filter((i) => String(i.addonBefore ?? '').includes(label))
  expect(matched.length, `找不到带标签的输入框: ${label}`).toBeGreaterThan(0)
  return matched.at(-1) as {
    value?: string
    status?: string
    onChange?: (e: { target: { value: string } }) => void
  }
}

async function flush() {
  await act(async () => {})
  await act(async () => {})
  await act(async () => {})
  await act(async () => {})
}

beforeEach(() => {
  h.listAssistantNodes.mockReset().mockResolvedValue(ok({ nodes }))
  h.listAssistantTodos.mockReset().mockResolvedValue(ok({ todos }))
  h.createAssistantTodo.mockReset()
  h.patchAssistantTodo.mockReset()
  h.deleteAssistantTodo.mockReset()
  h.getAssistantPolicy.mockReset().mockResolvedValue(ok(policy))
  h.updateAssistantPolicy.mockReset()
  h.rotateAssistantPin.mockReset()
  h.listAssistantTokens.mockReset().mockResolvedValue(ok({ tokens }))
  h.issueAssistantToken.mockReset()
  h.revokeAssistantToken.mockReset()
  h.messageSuccess.mockReset()
  h.messageError.mockReset()
  h.messageWarning.mockReset()
  h.buttons.length = 0
  h.inputs.length = 0
  h.cards.length = 0
  h.checkboxes.length = 0
  h.tags.length = 0
  h.alerts.length = 0
})

afterEach(async () => {
  if (root) {
    await act(async () => {
      root!.unmount()
    })
    root = null
  }
  cleanupGlobals()
})

describe('AssistantPage（#/assistant 桌面助手管理页）', () => {
  it('① 渲染三节点在线状态卡片', async () => {
    await mount()
    const titles = h.cards.map((c) => String(c.title ?? ''))
    expect(titles.some((t) => t.includes('laptop'))).toBe(true)
    expect(titles.some((t) => t.includes('node_a'))).toBe(true)
    expect(titles.some((t) => t.includes('node_b'))).toBe(true)
    const tagTexts = h.tags.map((tag) => String(tag.children ?? ''))
    expect(tagTexts.some((t) => t.includes('已连接'))).toBe(true)
    expect(tagTexts.some((t) => t.includes('未连接'))).toBe(true)
  })

  it('② 新增与勾选待办调用对应 API 并刷新列表', async () => {
    h.createAssistantTodo.mockResolvedValue(
      ok({ ...todos[0], todo_id: 'todo-2', title: '买牛奶' }),
    )
    h.patchAssistantTodo.mockResolvedValue(ok({ ...todos[0], completed: true }))
    await mount()

    const todoInput = h.inputs.find((i) => String(i.placeholder ?? '').includes('待办'))
    expect(todoInput, '应有新增待办输入框').toBeTruthy()
    await act(async () => {
      ;(todoInput!.onChange as (e: { target: { value: string } }) => void)({
        target: { value: '买牛奶' },
      })
    })
    await act(async () => {
      buttonByText('新增待办').onClick?.()
    })
    expect(h.createAssistantTodo).toHaveBeenCalledWith(defaultPrefs, { title: '买牛奶' })
    expect(h.listAssistantTodos.mock.calls.length).toBeGreaterThanOrEqual(2)

    const checkbox = h.checkboxes.find((c) => c.checked === false)
    expect(checkbox, '应有未完成待办的勾选框').toBeTruthy()
    await act(async () => {
      ;(checkbox!.onChange as (e: { target: { checked: boolean } }) => void)({
        target: { checked: true },
      })
    })
    expect(h.patchAssistantTodo).toHaveBeenCalledWith(defaultPrefs, {
      todo_id: 'todo-1',
      completed: true,
    })
  })

  it('③ 触发 PIN 轮换后清空输入框且不回显明文', async () => {
    h.rotateAssistantPin.mockResolvedValue(ok({ version: 2, delivered: 2 }))
    await mount()

    const pinInput = h.inputs.find((i) => String(i.placeholder ?? '').includes('PIN'))
    expect(pinInput, '应有常规 PIN 输入框').toBeTruthy()
    const plaintext = 'Secret-Pin-246810'
    await act(async () => {
      ;(pinInput!.onChange as (e: { target: { value: string } }) => void)({
        target: { value: plaintext },
      })
    })
    await act(async () => {
      await (buttonByText('轮换常规 PIN').onClick?.() as Promise<unknown> | undefined)
    })
    expect(h.rotateAssistantPin).toHaveBeenCalledWith(defaultPrefs, plaintext)
    const latestPinInput = h.inputs.filter((i) => String(i.placeholder ?? '').includes('PIN')).at(-1)
    expect(latestPinInput?.value).toBe('')
    expect(h.messageSuccess).toHaveBeenCalled()
    // 成功提示不得回显明文 PIN。
    expect(String(h.messageSuccess.mock.calls.at(-1)?.[0] ?? '')).not.toContain(plaintext)
  })

  it('④ 签发与吊销 L0/L1 Token 交互', async () => {
    h.issueAssistantToken
      .mockResolvedValueOnce(ok({ token_id: 'tok-l0', token: 'plain-token-l0', scope: 'l0_read' }))
      .mockResolvedValueOnce(ok({ token_id: 'tok-l1', token: 'plain-token-l1', scope: 'l1_write' }))
    h.revokeAssistantToken.mockResolvedValue(ok({ token_id: 'tok-1', revoked: true }))
    await mount()

    await act(async () => {
      await (buttonByText('签发 L0').onClick?.() as Promise<unknown> | undefined)
    })
    expect(h.issueAssistantToken.mock.calls[0]?.[1]).toBe('l0_read')
    expect(JSON.stringify(h.alerts)).toContain('plain-token-l0')

    await act(async () => {
      await (buttonByText('签发 L1').onClick?.() as Promise<unknown> | undefined)
    })
    expect(h.issueAssistantToken.mock.calls[1]?.[1]).toBe('l1_write')

    const revoke = h.buttons.find((b) => String(b['aria-label'] ?? '').includes('tok-1'))
    expect(revoke, '应有吊销 tok-1 的按钮').toBeTruthy()
    await act(async () => {
      await (revoke!.onClick as () => Promise<unknown>)()
    })
    expect(h.revokeAssistantToken).toHaveBeenCalledWith(defaultPrefs, 'tok-1')
    expect(h.listAssistantTokens.mock.calls.length).toBeGreaterThanOrEqual(2)
  })

  it('rejectsInvalidPolicyInputsWithoutSubmittingZero', async () => {
    h.updateAssistantPolicy.mockResolvedValue(
      ok({ ...policy, autoLockIdleSec: 600, faceLockThreshold: 0.9 }),
    )
    await mount()

    const idleMsg = zhCN['assistant.policy.idleSecInvalid']
    const faceMsg = zhCN['assistant.policy.faceThresholdInvalid']
    const cases: Array<{
      idle: string
      face: string
      expectIdle: boolean
      expectFace: boolean
    }> = [
      { idle: 'abc', face: '0.85', expectIdle: true, expectFace: false },
      { idle: '300', face: 'abc', expectIdle: false, expectFace: true },
      { idle: '', face: '0.85', expectIdle: true, expectFace: false },
      { idle: '300', face: '', expectIdle: false, expectFace: true },
      { idle: '0', face: '0.85', expectIdle: true, expectFace: false },
      { idle: '86401', face: '0.85', expectIdle: true, expectFace: false },
      { idle: '1.5', face: '0.85', expectIdle: true, expectFace: false },
      { idle: '300', face: '1.5', expectIdle: false, expectFace: true },
      { idle: '300', face: '-0.1', expectIdle: false, expectFace: true },
      { idle: 'NaN', face: 'Infinity', expectIdle: true, expectFace: true },
    ]

    for (const c of cases) {
      await act(async () => {
        inputByAddon('无操作回锁').onChange?.({ target: { value: c.idle } })
      })
      await act(async () => {
        inputByAddon('锁屏人脸阈值').onChange?.({ target: { value: c.face } })
      })
      // 只保留本次点击后渲染出的 Alert 记录，避免历史渲染残留干扰断言。
      h.alerts.length = 0
      await act(async () => {
        buttonByText('保存锁屏策略').onClick?.()
      })
      await flush()

      expect(
        h.updateAssistantPolicy,
        `非法输入不得提交请求: ${JSON.stringify(c)}`,
      ).not.toHaveBeenCalled()
      const msgs = h.alerts.map((a) => String(a.message ?? ''))
      expect(msgs.includes(idleMsg), `回锁错误提示: ${JSON.stringify(c)}`).toBe(c.expectIdle)
      expect(msgs.includes(faceMsg), `阈值错误提示: ${JSON.stringify(c)}`).toBe(c.expectFace)
      expect(inputByAddon('无操作回锁').status === 'error').toBe(c.expectIdle)
      expect(inputByAddon('锁屏人脸阈值').status === 'error').toBe(c.expectFace)
    }

    // 合法值（数字输入两端空白应被 trim）：仅发 1 次请求并携带解析后的数值。
    await act(async () => {
      inputByAddon('无操作回锁').onChange?.({ target: { value: ' 600 ' } })
    })
    await act(async () => {
      inputByAddon('锁屏人脸阈值').onChange?.({ target: { value: '0.9' } })
    })
    await act(async () => {
      buttonByText('保存锁屏策略').onClick?.()
    })
    await flush()
    expect(h.updateAssistantPolicy).toHaveBeenCalledTimes(1)
    expect(h.updateAssistantPolicy).toHaveBeenCalledWith(defaultPrefs, {
      authorizedUserIds: ['owner'],
      publicLockCardTypes: ['weather', 'holiday', 'almanac'],
      mirrorWhitelistPackages: ['ph.spacedesk.beta'],
      autoLockIdleSec: 600,
      faceLockThreshold: 0.9,
    })
  })

  it('preventsDuplicateSubmitWhileBusy', async () => {
    let resolveSave: ((v: unknown) => void) | undefined
    h.updateAssistantPolicy.mockReturnValue(
      new Promise((resolve) => {
        resolveSave = resolve
      }),
    )
    await mount()

    // 同一事件循环内同步连点两次：仅靠 disabled 渲染来不及拦截，必须同步 ref 防重入。
    await act(async () => {
      buttonByText('保存锁屏策略').onClick?.()
      buttonByText('保存锁屏策略').onClick?.()
    })
    await flush()
    expect(h.updateAssistantPolicy).toHaveBeenCalledTimes(1)
    expect(buttonByText('保存锁屏策略').disabled).toBe(true)
    expect(buttonByText('保存锁屏策略').loading).toBe(true)

    // 请求结束后 busy 复位，可再次提交。
    h.updateAssistantPolicy.mockResolvedValue(ok(policy))
    await act(async () => {
      resolveSave?.(ok(policy))
    })
    await flush()
    expect(buttonByText('保存锁屏策略').disabled).toBe(false)
    await act(async () => {
      buttonByText('保存锁屏策略').onClick?.()
    })
    await flush()
    expect(h.updateAssistantPolicy).toHaveBeenCalledTimes(2)

    // 第二类写操作：Token 签发同样具备同步防重入与 busy 禁用。
    let resolveIssue: ((v: unknown) => void) | undefined
    h.issueAssistantToken.mockReturnValue(
      new Promise((resolve) => {
        resolveIssue = resolve
      }),
    )
    await act(async () => {
      buttonByText('签发 L0').onClick?.()
      buttonByText('签发 L0').onClick?.()
    })
    await flush()
    expect(h.issueAssistantToken).toHaveBeenCalledTimes(1)
    expect(buttonByText('签发 L0').disabled).toBe(true)
    await act(async () => {
      resolveIssue?.(ok({ token_id: 'tok-l0', token: 'plain-token-l0', scope: 'l0_read' }))
    })
    await flush()
    expect(buttonByText('签发 L0').disabled).toBe(false)
  })

  it('todoDeleteErrorUsesDeleteFailKey', async () => {
    await mount()
    const deleteBtn = () => {
      const matched = h.buttons.filter((b) =>
        String(b['aria-label'] ?? '').includes('删除待办 todo-1'),
      )
      expect(matched.length, '应有删除 todo-1 的按钮').toBeGreaterThan(0)
      return matched.at(-1) as { onClick: () => unknown }
    }

    // 异常且 message 为空：回落到 deleteFail，而不是 updateFail。
    h.deleteAssistantTodo.mockRejectedValueOnce(new Error(''))
    await act(async () => {
      deleteBtn().onClick()
    })
    await flush()
    expect(h.messageError).toHaveBeenLastCalledWith(zhCN['assistant.todos.deleteFail'])
    expect(h.messageError).not.toHaveBeenCalledWith(zhCN['assistant.todos.updateFail'])

    // 失败信封且 error.message 为空：同样回落到 deleteFail。
    h.deleteAssistantTodo.mockResolvedValueOnce({
      ok: false,
      error: { code: 'denied', message: '' },
    })
    await act(async () => {
      deleteBtn().onClick()
    })
    await flush()
    expect(h.messageError).toHaveBeenLastCalledWith(zhCN['assistant.todos.deleteFail'])
    expect(h.messageError).toHaveBeenCalledTimes(2)
  })

  it('pinSubmitPreservesWhitespaceAndValidatesLength', async () => {
    h.rotateAssistantPin.mockResolvedValue(ok({ version: 3, delivered: 1 }))
    await mount()
    const pinInput = () =>
      h.inputs.filter((i) => String(i.placeholder ?? '').includes('PIN')).at(-1) as {
        value?: string
        onChange?: (e: { target: { value: string } }) => void
      }
    const setPin = async (v: string) => {
      await act(async () => {
        pinInput().onChange?.({ target: { value: v } })
      })
    }
    const clickRotate = async () => {
      await act(async () => {
        buttonByText('轮换常规 PIN').onClick?.()
      })
      await flush()
    }

    // 5 字节：拒绝、提示 required、不清空输入。
    await setPin('12345')
    await clickRotate()
    expect(h.rotateAssistantPin).not.toHaveBeenCalled()
    expect(h.messageWarning).toHaveBeenLastCalledWith(zhCN['assistant.pin.required'])
    expect(pinInput().value).toBe('12345')

    // 首尾空格原样提交（严禁 trim），成功后清空输入框。
    await setPin(' 123456 ')
    await clickRotate()
    expect(h.rotateAssistantPin).toHaveBeenLastCalledWith(defaultPrefs, ' 123456 ')
    expect(h.rotateAssistantPin).toHaveBeenCalledTimes(1)
    expect(pinInput().value).toBe('')

    // 尾随空格凑够 6 字节：允许原样提交（若 trim 会只剩 5 位而被拒）。
    await setPin('12345 ')
    await clickRotate()
    expect(h.rotateAssistantPin).toHaveBeenLastCalledWith(defaultPrefs, '12345 ')
    expect(h.rotateAssistantPin).toHaveBeenCalledTimes(2)

    // 超过 64 字节：拒绝并提示 tooLong，不清空输入。
    const tooLongAscii = 'a'.repeat(65)
    await setPin(tooLongAscii)
    await clickRotate()
    expect(h.rotateAssistantPin).toHaveBeenCalledTimes(2)
    expect(h.messageWarning).toHaveBeenLastCalledWith(zhCN['assistant.pin.tooLong'])
    expect(pinInput().value).toBe(tooLongAscii)

    // 多字节按 UTF-8 字节计长：22 个汉字 = 66 字节 > 64（按 .length 仅 22 会被误放行）。
    const tooLongCjk = '秀'.repeat(22)
    await setPin(tooLongCjk)
    await clickRotate()
    expect(h.rotateAssistantPin).toHaveBeenCalledTimes(2)
    expect(h.messageWarning).toHaveBeenLastCalledWith(zhCN['assistant.pin.tooLong'])
    expect(pinInput().value).toBe(tooLongCjk)

    // 64 字节边界允许提交。
    await setPin('a'.repeat(64))
    await clickRotate()
    expect(h.rotateAssistantPin).toHaveBeenCalledTimes(3)
    expect(h.rotateAssistantPin).toHaveBeenLastCalledWith(defaultPrefs, 'a'.repeat(64))
  })

  it('issuedTokenPlaintextClearedOnRefreshAndManualClear', async () => {
    h.issueAssistantToken.mockResolvedValue(
      ok({ token_id: 'tok-l0', token: 'plain-token-l0', scope: 'l0_read' }),
    )
    await mount()
    // 不清空探针历史：用「点击前的记录条数」作为边界，只断言新渲染的结果，
    // 这样既能证明明文确实出现过，也能证明清除动作触发了新渲染。
    const alertsSince = (from: number) => JSON.stringify(h.alerts.slice(from))
    const clickIssue = async () => {
      const from = h.alerts.length
      await act(async () => {
        buttonByText('签发 L0').onClick?.()
      })
      await flush()
      return from
    }

    const issue1From = await clickIssue()
    expect(alertsSince(issue1From)).toContain('plain-token-l0')

    // 显式「清除」按钮：必须发生新渲染（空操作的 handleClearToken 不会引起重渲染），
    // 且新渲染中不再出现明文与「清除」按钮。
    const alertsBeforeClear = h.alerts.length
    const buttonsBeforeClear = h.buttons.length
    await act(async () => {
      buttonByText('清除').onClick?.()
    })
    await flush()
    expect(h.buttons.length, '清除必须触发重新渲染').toBeGreaterThan(buttonsBeforeClear)
    expect(alertsSince(alertsBeforeClear)).not.toContain('plain-token-l0')
    expect(
      h.buttons
        .slice(buttonsBeforeClear)
        .some((b) => String(b.children ?? '').includes('清除')),
      '清除后不应再渲染清除按钮',
    ).toBe(false)

    // 再次签发后明文重新显示；点击刷新列表按钮应自动清除明文并重新拉取列表。
    const issue2From = await clickIssue()
    expect(alertsSince(issue2From)).toContain('plain-token-l0')
    const callsBefore = h.listAssistantTokens.mock.calls.length
    const refreshBtn = h.buttons
      .filter((b) => String(b['aria-label'] ?? '').includes('刷新 Token 列表'))
      .at(-1) as { onClick?: () => unknown } | undefined
    expect(refreshBtn, '应有刷新 Token 列表按钮').toBeTruthy()
    const alertsBeforeRefresh = h.alerts.length
    await act(async () => {
      refreshBtn?.onClick?.()
    })
    await flush()
    expect(alertsSince(alertsBeforeRefresh)).not.toContain('plain-token-l0')
    expect(h.listAssistantTokens.mock.calls.length).toBeGreaterThan(callsBefore)
  })
})
