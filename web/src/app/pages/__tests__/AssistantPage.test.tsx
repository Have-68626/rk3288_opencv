// A5-1：桌面助手管理页（#/assistant）单测。
//
// 环境：node（本仓未装 jsdom），沿用 PersonsPage.test.tsx 的「最小 DOM + createRoot +
// 模块 mock」范式。antd 组件以探针替换并记录 props，交互通过探针回调驱动。
//
// 被钉住的语义（对应任务卡 A5-1 验收）：
//   ① 渲染三节点在线状态卡片（laptop / node_a / node_b）；
//   ② 新增与勾选待办分别调用 POST / PATCH /api/v1/assistant/todos 并刷新列表；
//   ③ 触发 PIN 轮换后立即清空输入框，且页面任何位置不回显明文；
//   ④ 签发 L0/L1 Token 与吊销 Token 交互调用对应 API。
import { act } from 'react'
import { createRoot, type Root } from 'react-dom/client'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'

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
    return React.createElement('div', null, props.children as never)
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
      return React.createElement('div', null, String(props.message ?? ''))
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
  return matched.at(-1) as { onClick?: () => unknown }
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
})
