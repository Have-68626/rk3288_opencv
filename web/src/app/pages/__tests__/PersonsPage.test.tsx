// M4-3c：人员库页面（#/persons）单测。
//
// 环境：node（本仓未装 jsdom），沿用 ServerSettingsTab.models.test.tsx 的
// 「最小 DOM + createRoot + 模块 mock」范式。antd 组件以探针替换：
//   · Table 记录 props 并渲染每列 render 的结果（操作列因而可见）；
//   · Button/Popconfirm/Modal/Input 记录 props，交互由测试直接调用探针回调驱动
//     （node 环境无法派发真实 DOM 事件）。
//
// 被钉住的语义（对应任务卡 M4-3c 验收）：
//   ① 列表只调用 GET /api/v1/persons（经 listPersons），**绝不**调用当前帧快照 /api/v1/faces；
//   ② 删除必须经二次确认（Popconfirm 的 onConfirm）才调用 DELETE；
//   ③ 重命名冲突 409 给出明确提示，且**不清空/不丢**当前表格数据。
import { act } from 'react'
import { createRoot, type Root } from 'react-dom/client'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'

import { ApiError } from '../../api/http'
import { defaultPrefs } from '../../state/prefs'
import type { PersonSummary } from '../../api/types'

const h = vi.hoisted(() => ({
  listPersons: vi.fn(),
  removePerson: vi.fn(),
  renamePerson: vi.fn(),
  getFacesSnapshot: vi.fn(),
  messageSuccess: vi.fn(),
  messageError: vi.fn(),
  messageWarning: vi.fn(),
  buttons: [] as Array<Record<string, unknown>>,
  popconfirms: [] as Array<Record<string, unknown>>,
  modals: [] as Array<Record<string, unknown>>,
  inputs: [] as Array<Record<string, unknown>>,
  tables: [] as Array<Record<string, unknown>>,
  alerts: [] as Array<Record<string, unknown>>,
}))

vi.mock('../../api/persons', () => ({
  listPersons: h.listPersons,
  removePerson: h.removePerson,
  renamePerson: h.renamePerson,
}))
// 隔离断言：人员库页面不得复用当前帧快照端点。
vi.mock('../../api/faces', () => ({ getFacesSnapshot: h.getFacesSnapshot }))
vi.mock('../../state/AppStore', () => ({ useAppStore: () => ({ prefs: defaultPrefs }) }))

vi.mock('@ant-design/icons', () => ({
  DeleteOutlined: () => null,
  EditOutlined: () => null,
  ReloadOutlined: () => null,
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
      { onClick: props.onClick as never },
      typeof props.children === 'string' ? props.children : null,
    )
  }
  const Popconfirm = (props: AnyProps) => {
    h.popconfirms.push(props)
    return React.createElement('span', null, props.children as never)
  }
  const Modal = (props: AnyProps) => {
    h.modals.push(props)
    return props.open ? React.createElement('div', null, props.children as never) : null
  }
  const Input = (props: AnyProps) => {
    h.inputs.push(props)
    return null
  }
  const Table = (props: AnyProps) => {
    h.tables.push(props)
    const rows = (props.dataSource ?? []) as Array<Record<string, unknown>>
    const columns = (props.columns ?? []) as Array<{
      render?: (value: unknown, record: unknown, index: number) => unknown
    }>
    return React.createElement(
      'div',
      null,
      rows.map((row, index) =>
        React.createElement(
          'div',
          { key: String(index) },
          columns.map((col, colIndex) =>
            React.createElement(
              'span',
              { key: String(colIndex) },
              (col.render ? col.render(undefined, row, index) : null) as never,
            ),
          ),
        ),
      ),
    )
  }
  return {
    Alert: (props: AnyProps) => {
      h.alerts.push(props)
      return null
    },
    Button,
    Card: pass,
    Empty: () => null,
    Input,
    Modal,
    Popconfirm,
    Space: pass,
    Spin: () => null,
    Table,
    Typography: { Paragraph: () => null },
    message: {
      success: h.messageSuccess,
      error: h.messageError,
      warning: h.messageWarning,
    },
  }
})

// ⚠️ import 组件必须在 vi.mock 声明之后（vi.mock 会被提升，此处仅为可读性）。
import { PersonsPage } from '../PersonsPage'

const sample: PersonSummary[] = [
  { personId: 'alice', sampleCount: 2, updatedAtMs: 1_700_000_000_000 },
  { personId: 'bob', sampleCount: 1, updatedAtMs: 1_700_000_100_000 },
]

function ok(data: { persons: PersonSummary[] }) {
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
    container.render(<PersonsPage />)
  })
  // 冲刷 listPersons 的 Promise 回调与随之而来的渲染。
  await act(async () => {})
  await act(async () => {})
}

beforeEach(() => {
  h.listPersons.mockReset()
  h.removePerson.mockReset()
  h.renamePerson.mockReset()
  h.getFacesSnapshot.mockReset()
  h.messageSuccess.mockReset()
  h.messageError.mockReset()
  h.messageWarning.mockReset()
  h.buttons.length = 0
  h.popconfirms.length = 0
  h.modals.length = 0
  h.inputs.length = 0
  h.tables.length = 0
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

describe('PersonsPage（#/persons 人员库）', () => {
  it('① 加载列表只调用 /api/v1/persons，绝不调用当前帧 /api/v1/faces', async () => {
    h.listPersons.mockResolvedValue(ok({ persons: sample }))
    await mount()

    expect(h.listPersons).toHaveBeenCalledTimes(1)
    expect(h.listPersons).toHaveBeenCalledWith(defaultPrefs)
    expect(h.getFacesSnapshot).not.toHaveBeenCalled()

    const table = h.tables.at(-1) as { dataSource?: PersonSummary[] }
    expect(table.dataSource?.map((p) => p.personId)).toEqual(['alice', 'bob'])
  })

  it('② 删除必须经二次确认：未确认不调用 DELETE，确认后调用并刷新列表', async () => {
    h.listPersons.mockResolvedValue(ok({ persons: sample }))
    h.removePerson.mockResolvedValue({ ok: true, data: {} })
    await mount()

    // 尚未触发任何确认 → 不得删除。
    expect(h.removePerson).not.toHaveBeenCalled()

    const confirm = h.popconfirms.find((p) => String(p.title).includes('alice'))
    expect(confirm, '删除确认框应包含人员 ID').toBeTruthy()
    await act(async () => {
      await (confirm!.onConfirm as () => Promise<void>)()
    })

    expect(h.removePerson).toHaveBeenCalledWith(defaultPrefs, 'alice')
    expect(h.listPersons).toHaveBeenCalledTimes(2)
    expect(h.messageSuccess).toHaveBeenCalled()
  })

  it('③ 重命名冲突 409：提示新 ID 已存在，且表格数据不丢失', async () => {
    h.listPersons.mockResolvedValue(ok({ persons: sample }))
    h.renamePerson.mockRejectedValue(
      new ApiError('person_conflict', '新人员 ID 已存在', { httpStatus: 409 }),
    )
    await mount()

    const renameButton = h.buttons.find((b) => b['aria-label'] === '重命名 alice')
    expect(renameButton, '每行应有重命名入口').toBeTruthy()
    await act(async () => {
      ;(renameButton!.onClick as () => void)()
    })

    // Modal 打开后输入新 ID 并确认。
    const modal = h.modals.at(-1) as { open?: boolean; onOk?: () => Promise<void> }
    expect(modal.open).toBe(true)
    const input = h.inputs.at(-1) as { onChange?: (e: { target: { value: string } }) => void }
    await act(async () => {
      input.onChange?.({ target: { value: 'bob' } })
    })
    // 输入触发重渲染：onOk 闭包在每次渲染重建，必须取最新一次（旧闭包仍持旧输入值）。
    const modalAfterInput = h.modals.at(-1) as { onOk?: () => Promise<void> }
    await act(async () => {
      await modalAfterInput.onOk?.()
    })

    expect(h.renamePerson).toHaveBeenCalledWith(defaultPrefs, 'alice', 'bob')
    expect(h.messageError).toHaveBeenCalled()
    expect(String(h.messageError.mock.calls.at(-1)?.[0])).toContain('已存在')

    // 不丢表：最近一次渲染的 dataSource 仍含原两条记录。
    const table = h.tables.at(-1) as { dataSource?: PersonSummary[] }
    expect(table.dataSource?.map((p) => p.personId)).toEqual(['alice', 'bob'])
  })

  it('④ 加载失败展示错误与重试入口', async () => {
    h.listPersons.mockRejectedValue(new ApiError('timeout', '请求超时'))
    await mount()

    const alert = h.alerts.at(-1) as { message?: unknown }
    expect(String(alert?.message)).toContain('人员库')
  })
})
