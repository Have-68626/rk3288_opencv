// M4-4：LocalSettingsTab 英文渲染接线测试。
//
// 环境：node（无 jsdom），沿用本仓「最小 DOM + createRoot + 模块 mock」范式。
// antd 组件替换为记录 props 的探针；语言通过 mock 的 prefs.language='en-US' 驱动，
// 英文词典为动态 import，测试冲刷微任务等待其到达后断言：
//   · 卡片标题、折叠面板标题、表单标签、鉴权按钮全部渲染英文；
//   · 旧提示「English 目前仅切换组件库语言…」已移除（页面 extra 中不再出现该口径）。
import { act } from 'react'
import { createRoot, type Root } from 'react-dom/client'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'

import { defaultPrefs } from '../../state/prefs'

const h = vi.hoisted(() => ({
  items: [] as Array<Record<string, unknown>>,
  collapse: [] as Array<Record<string, unknown>>,
  cards: [] as Array<Record<string, unknown>>,
  buttons: [] as Array<Record<string, unknown>>,
  inputs: [] as Array<Record<string, unknown>>,
  selects: [] as Array<Record<string, unknown>>,
  alerts: [] as Array<Record<string, unknown>>,
  setFieldsValue: vi.fn(),
}))

vi.mock('../../state/AppStore', () => ({
  useAppStore: () => ({
    prefs: { ...defaultPrefs, language: 'en-US' },
    setPrefs: vi.fn(),
  }),
}))

// 鉴权 token 的读写会触碰 localStorage；本测试只关心文案接线，替换为内存桩。
vi.mock('../../state/prefs', async (importOriginal) => {
  const actual = await importOriginal<typeof import('../../state/prefs')>()
  return {
    ...actual,
    getApiToken: () => '',
    setApiToken: vi.fn(),
    clearApiToken: vi.fn(),
  }
})

vi.mock('@ant-design/icons', () => ({
  DeleteOutlined: () => null,
  SaveOutlined: () => null,
}))

vi.mock('antd', async () => {
  const React = await import('react')
  type P = Record<string, unknown>
  const pass = ({ children }: { children?: unknown }) =>
    React.createElement(React.Fragment, null, children as never)
  const Form = Object.assign(pass, {
    Item: (props: P) => {
      h.items.push(props)
      return null
    },
    useForm: () => [{ setFieldsValue: h.setFieldsValue }],
  })
  const Collapse = (props: P) => {
    h.collapse.push(props)
    const items = (props.items ?? []) as Array<{ key: string; label?: unknown; children?: unknown }>
    return React.createElement(
      React.Fragment,
      null,
      items.map((item) =>
        React.createElement(
          'div',
          { key: item.key },
          item.label as never,
          item.children as never,
        ),
      ),
    )
  }
  const Card = (props: P) => {
    h.cards.push(props)
    return React.createElement(React.Fragment, null, props.title as never, props.children as never)
  }
  const Button = (props: P) => {
    h.buttons.push(props)
    return null
  }
  const Select = (props: P) => {
    h.selects.push(props)
    return null
  }
  const Input = Object.assign(
    (props: P) => {
      h.inputs.push(props)
      return null
    },
    {
      Password: (props: P) => {
        h.inputs.push(props)
        return null
      },
    },
  )
  const InputNumber = () => null
  return {
    Alert: (props: P) => {
      h.alerts.push(props)
      return null
    },
    Button,
    Card,
    Collapse,
    Form,
    Input,
    InputNumber,
    Select,
    Space: pass,
    message: { info: vi.fn(), success: vi.fn() },
  }
})

import { LocalSettingsTab } from '../LocalSettingsTab'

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
  return { makeContainer: () => ({ ...element(), ownerDocument: documentObj }) }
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
    container.render(<LocalSettingsTab />)
  })
  // 等待英文词典动态 import 完成并触发重渲染（真实定时器，确保模块加载完成）。
  // 有界轮询至多 2s：并行测试下模块变换/导入偶发超过固定 50ms，避免时序抖动。
  for (let i = 0; i < 200; i += 1) {
    await act(async () => {
      await new Promise((resolve) => setTimeout(resolve, 10))
    })
    if (h.cards.some((c) => c.title === 'App settings (local, stored in localStorage)')) {
      break
    }
  }
  // 探针会累积「中文首渲染 + 英文重渲染」两次记录；清空后强制再渲染一次，
  // 使断言只看到英文词典生效后的输出。
  h.items.length = 0
  h.collapse.length = 0
  h.cards.length = 0
  h.buttons.length = 0
  h.inputs.length = 0
  h.selects.length = 0
  h.alerts.length = 0
  await act(async () => {
    container.render(<LocalSettingsTab />)
  })
}

beforeEach(() => {
  h.items.length = 0
  h.collapse.length = 0
  h.cards.length = 0
  h.buttons.length = 0
  h.inputs.length = 0
  h.selects.length = 0
  h.alerts.length = 0
  h.setFieldsValue.mockReset()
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

describe('LocalSettingsTab 英文渲染（M4-4）', () => {
  it('卡片/面板/表单标签与鉴权按钮渲染英文，且不再出现「仅组件库语言」限制提示', async () => {
    await mount()

    const cardTitles = h.cards.map((c) => c.title)
    expect(cardTitles).toContain('App settings (local, stored in localStorage)')
    expect(cardTitles).toContain('Backend auth (API token, stored separately)')

    const collapseItems = (h.collapse.at(-1)?.items ?? []) as Array<{ label?: unknown }>
    const sectionLabels = collapseItems.map((i) => i.label)
    expect(sectionLabels).toContain('Basics (theme / language / start page)')
    expect(sectionLabels).toContain('Advanced (API timeout / log level / cache strategy)')

    const labels = h.items.map((i) => i.label)
    expect(labels).toContain('Language')
    expect(labels).toContain('Start page')
    expect(labels).toContain('API timeout (ms)')
    expect(labels).toContain('Cache strategy')
    expect(labels).not.toContain('语言')

    const buttonTexts = h.buttons.map((b) => b.children)
    expect(buttonTexts).toContain('Save token')
    expect(buttonTexts).toContain('Clear token')

    const languageItem = h.items.find((i) => i.label === 'Language')
    expect(String(languageItem?.extra ?? '')).not.toContain('仅切换组件库语言')
  })
})
