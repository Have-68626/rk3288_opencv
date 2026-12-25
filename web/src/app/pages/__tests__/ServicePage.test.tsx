// Task W2-4（W-04）：服务管理页（#/service）单测。
//
// 环境：node（本仓未装 jsdom），沿用 PersonsPage.test.tsx / AssistantPage.test.tsx 的
// 「最小 DOM + createRoot + 模块 mock」范式。antd 组件以探针替换并记录 props。
//
// 与既有页面单测的关键差别：本文件**不 mock** ServiceApi 与 api/http，改用全局 fetch 桩
// 驱动真实请求层。这样「确认后仅发 1 次 POST 且带正确 Authorization 头」是在真实
// coreRequest 路径上断言的（getApiToken → localStorage → Authorization），而不是只断言
// 一个被 mock 的函数被调用；UI 门控（未确认不发请求）同样以真实 fetch 次数为准。
//
// 被钉住的语义（对应任务卡 W2-4 验收）：
//   ① 加载成功渲染 health / PID / 端口 / 版本 / 运行时长 / 最近退出原因等字段；
//   ② Stop/Restart 未点二次确认绝不发 POST；取消不发；确认后仅发 1 次带 Authorization；
//   ③ 503 service_guard_unavailable 显示可读不可用提示，并禁用 Start/Stop/Restart；
//   ④ 操作进行中（busy）防连点，成功后用返回快照更新状态；
//   ⑤ 非 503 加载失败显示错误与重试，重试成功后恢复渲染；
//   ⑥ 操作返回 503 时转为不可用并禁用按钮。
import { act } from 'react'
import { createRoot, type Root } from 'react-dom/client'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'

import { API_TOKEN_STORAGE_KEY, defaultPrefs } from '../../state/prefs'
import type { ServiceStatus } from '../ServiceApi'

// 测试用合成 Admin Token：仅用于断言请求头透传，严禁换成真实凭据。
const TEST_TOKEN = 'test-admin-token'

const h = vi.hoisted(() => ({
  messageSuccess: vi.fn(),
  messageError: vi.fn(),
  messageWarning: vi.fn(),
  buttons: [] as Array<Record<string, unknown>>,
  modals: [] as Array<Record<string, unknown>>,
  alerts: [] as Array<Record<string, unknown>>,
  descItems: [] as Array<Record<string, unknown>>,
  tags: [] as Array<Record<string, unknown>>,
  // 透传组件渲染过的字符串子节点（用于断言文案确实被渲染，而非仅存在于 props）。
  texts: [] as string[],
}))

// 注意：这里只 mock AppStore；ServiceApi / api/http / i18n / state/prefs 均走真实实现。
vi.mock('../../state/AppStore', () => ({ useAppStore: () => ({ prefs: defaultPrefs }) }))

vi.mock('@ant-design/icons', () => ({
  PlayCircleOutlined: () => null,
  ReloadOutlined: () => null,
  StopOutlined: () => null,
}))

vi.mock('antd', async () => {
  const React = await import('react')
  type AnyProps = Record<string, unknown>
  // 透传并记录字符串子节点：文案渲染断言不依赖真实 DOM 树。
  const pass = ({ children }: { children?: unknown }) => {
    if (typeof children === 'string') h.texts.push(children)
    return React.createElement(React.Fragment, null, children as never)
  }
  const Button = (props: AnyProps) => {
    h.buttons.push(props)
    return React.createElement(
      'button',
      {
        onClick: props.onClick as never,
        disabled: Boolean(props.disabled),
        'data-testid': props['data-testid'] as never,
      },
      typeof props.children === 'string' ? props.children : null,
    )
  }
  const DescriptionsItem = (props: AnyProps) => {
    h.descItems.push(props)
    return React.createElement(React.Fragment, null, props.children as never)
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
      return React.createElement(
        React.Fragment,
        null,
        props.message as never,
        props.description as never,
        props.action as never,
      )
    },
    Button,
    Card: (props: AnyProps) =>
      React.createElement(
        React.Fragment,
        null,
        props.title as never,
        props.extra as never,
        props.children as never,
      ),
    Descriptions: Object.assign(pass, { Item: DescriptionsItem }),
    Modal: (props: AnyProps) => {
      h.modals.push(props)
      return props.open ? React.createElement(React.Fragment, null, props.children as never) : null
    },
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

import { ServicePage } from '../ServicePage'

const runningStatus: ServiceStatus = {
  pid: 4242,
  port: 8080,
  version: 'v1.2.3-test',
  uptime_ms: 93000,
  last_exit_reason: 'engine_exit_code_3',
  health: 'running',
  restart_count: 2,
  next_restart_delay_ms: 1500,
  bound_port: 5174,
}

// 记录的 fetch 调用形状（只需断言 URL / method / Authorization 头）。
interface FetchCall {
  url: string
  method: string
  headers: Record<string, string>
  body?: string
}

let fetchCalls: FetchCall[] = []
let respond: (call: FetchCall) => Response | Promise<Response>

function reply(status: number, body: unknown): Response {
  return {
    ok: status >= 200 && status < 300,
    status,
    text: async () => JSON.stringify(body),
  } as unknown as Response
}

// 最小 localStorage 桩：getApiToken() 从该存储读取 Bearer token。
function installStorage() {
  const backing = new Map<string, string>()
  const storage = {
    getItem: (k: string) => backing.get(k) ?? null,
    setItem: (k: string, v: string) => {
      backing.set(k, String(v))
    },
    removeItem: (k: string) => {
      backing.delete(k)
    },
    clear: () => {
      backing.clear()
    },
  }
  vi.stubGlobal('localStorage', storage)
}

function installFetch() {
  fetchCalls = []
  const fetchMock = vi.fn(async (input: string, init?: RequestInit) => {
    const call: FetchCall = {
      url: String(input),
      method: (init?.method ?? 'GET').toUpperCase(),
      headers: (init?.headers ?? {}) as Record<string, string>,
      body: typeof init?.body === 'string' ? init.body : undefined,
    }
    fetchCalls.push(call)
    return respond(call)
  })
  vi.stubGlobal('fetch', fetchMock)
  return fetchMock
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
  for (const k of ['document', 'window', 'IS_REACT_ACT_ENVIRONMENT', 'HTMLIFrameElement', 'localStorage']) {
    delete g[k]
  }
}

let root: Root | null = null

async function flush() {
  await act(async () => {})
  await act(async () => {})
  await act(async () => {})
}

async function mount() {
  const env = installMinimalDom()
  const container = createRoot(env.makeContainer() as unknown as Element)
  root = container
  await act(async () => {
    container.render(<ServicePage />)
  })
  await flush()
}

function buttonByTestId(testId: string) {
  const matched = h.buttons.filter((b) => b['data-testid'] === testId)
  expect(matched.length, `找不到按钮: ${testId}`).toBeGreaterThan(0)
  // 状态变更会重渲染：取最新一次渲染的按钮，其闭包持有最新状态。
  return matched.at(-1) as {
    onClick?: () => unknown
    disabled?: boolean
    loading?: boolean
    children?: unknown
  }
}

async function click(testId: string) {
  const btn = buttonByTestId(testId)
  await act(async () => {
    await btn.onClick?.()
  })
  await flush()
}

function openModal() {
  // 页面只有一个 Modal 实例：以最新一次渲染记录为准，避免历史 open:true 记录干扰关闭断言。
  const latest = h.modals.at(-1)
  return latest && latest.open ? latest : undefined
}

// 递归提取 React 节点文本：Descriptions.Item 的值包在带 data-testid 的 span 内。
function textOf(node: unknown): string {
  if (typeof node === 'string' || typeof node === 'number') return String(node)
  if (Array.isArray(node)) return node.map(textOf).join('')
  if (node && typeof node === 'object' && 'props' in node) {
    return textOf((node as { props?: { children?: unknown } }).props?.children)
  }
  return ''
}

function descValue(label: string): string {
  const item = h.descItems.filter((i) => String(i.label) === label).at(-1)
  return textOf(item?.children)
}

function latestTag(): string {
  return String(h.tags.at(-1)?.children ?? '')
}

beforeEach(() => {
  installStorage()
  localStorage.setItem(API_TOKEN_STORAGE_KEY, TEST_TOKEN)
  respond = () => reply(200, { ok: true, data: runningStatus })
  installFetch()
  h.messageSuccess.mockReset()
  h.messageError.mockReset()
  h.messageWarning.mockReset()
  h.buttons.length = 0
  h.modals.length = 0
  h.alerts.length = 0
  h.descItems.length = 0
  h.tags.length = 0
  h.texts.length = 0
})

afterEach(async () => {
  if (root) {
    await act(async () => {
      root!.unmount()
    })
    root = null
  }
  vi.unstubAllGlobals()
  cleanupGlobals()
})

describe('ServicePage（#/service 服务管理页）', () => {
  it('① 加载成功渲染健康状态、PID、端口、版本、运行时长与退出原因等字段', async () => {
    await mount()
    expect(h.alerts).toHaveLength(0)
    const labels = h.descItems.map((i) => String(i.label))
    for (const label of [
      '健康状态',
      '进程 PID',
      '引擎端口',
      '守护控制端口',
      '版本',
      '运行时长',
      '最近退出原因',
      '重启次数',
      '下次重启延迟',
    ]) {
      expect(labels, `缺少字段标签: ${label}`).toContain(label)
    }
    expect(descValue('进程 PID')).toBe('4242')
    expect(descValue('引擎端口')).toBe('8080')
    expect(descValue('守护控制端口')).toBe('5174')
    expect(descValue('版本')).toBe('v1.2.3-test')
    expect(descValue('运行时长')).toBe('01:33')
    expect(descValue('最近退出原因')).toBe('engine_exit_code_3')
    expect(descValue('重启次数')).toBe('2')
    expect(descValue('下次重启延迟')).toBe('1500 毫秒')
    expect(latestTag()).toBe('running')
    // 通过真实 http 层发出 GET，并自动附加 Bearer 头（token 来自 localStorage）。
    expect(fetchCalls).toHaveLength(1)
    expect(fetchCalls[0].method).toBe('GET')
    expect(fetchCalls[0].url).toContain('/api/v1/service/status')
    expect(fetchCalls[0].headers.Authorization).toBe(`Bearer ${TEST_TOKEN}`)
  })

  it('② 停止/重启未点二次确认绝不发 POST；取消不发；确认后仅发 1 次带 Authorization 请求', async () => {
    let status: ServiceStatus = { ...runningStatus }
    respond = (call) => {
      if (call.method === 'GET') return reply(200, { ok: true, data: status })
      if (call.url.endsWith('/api/v1/service/stop')) {
        status = { ...status, health: 'stopped', pid: 0 }
        return reply(200, { ok: true, data: status })
      }
      if (call.url.endsWith('/api/v1/service/restart')) {
        status = { ...status, health: 'running', pid: 4242, restart_count: status.restart_count + 1 }
        return reply(200, { ok: true, data: status })
      }
      throw new Error(`unexpected ${call.method} ${call.url}`)
    }
    await mount()
    expect(fetchCalls.filter((c) => c.method === 'POST')).toHaveLength(0)

    // 停止：点击按钮仅打开确认框，绝不发 POST。
    await click('service-stop')
    expect(fetchCalls.filter((c) => c.method === 'POST')).toHaveLength(0)
    let modal = openModal()
    expect(modal?.title).toBe('确认停止引擎？')
    expect(modal?.okText).toBe('确认停止')
    expect(modal?.cancelText).toBe('取消')
    // 取消：关闭确认框且仍不发 POST。
    await act(async () => {
      ;(modal!.onCancel as () => void)()
    })
    expect(openModal()).toBeUndefined()
    expect(fetchCalls.filter((c) => c.method === 'POST')).toHaveLength(0)

    // 再次点击并确认：仅 1 次 POST /stop，带正确 Authorization，状态随返回快照更新。
    await click('service-stop')
    modal = openModal()
    expect(modal, '确认停止弹窗应打开').toBeTruthy()
    await act(async () => {
      await (modal!.onOk as () => unknown)()
    })
    await flush()
    const stopPosts = fetchCalls.filter((c) => c.method === 'POST')
    expect(stopPosts).toHaveLength(1)
    expect(stopPosts[0].url).toContain('/api/v1/service/stop')
    expect(stopPosts[0].headers.Authorization).toBe(`Bearer ${TEST_TOKEN}`)
    expect(openModal()).toBeUndefined()
    expect(h.messageSuccess).toHaveBeenCalled()
    expect(latestTag()).toBe('stopped')
    expect(descValue('进程 PID')).toBe('0')

    // 重启：未确认不发 POST；取消不发；确认仅 1 次。
    await click('service-restart')
    expect(fetchCalls.filter((c) => c.method === 'POST')).toHaveLength(1)
    modal = openModal()
    expect(modal?.title).toBe('确认重启引擎？')
    expect(modal?.okText).toBe('确认重启')
    await act(async () => {
      ;(modal!.onCancel as () => void)()
    })
    expect(fetchCalls.filter((c) => c.method === 'POST')).toHaveLength(1)

    await click('service-restart')
    modal = openModal()
    expect(modal, '确认重启弹窗应打开').toBeTruthy()
    await act(async () => {
      await (modal!.onOk as () => unknown)()
    })
    await flush()
    const posts = fetchCalls.filter((c) => c.method === 'POST')
    expect(posts).toHaveLength(2)
    expect(posts[1].url).toContain('/api/v1/service/restart')
    expect(posts[1].headers.Authorization).toBe(`Bearer ${TEST_TOKEN}`)
    expect(latestTag()).toBe('running')
    expect(descValue('重启次数')).toBe('3')
  })

  it('③ 503 service_guard_unavailable 显示不可用提示并禁用启动/停止/重启按钮', async () => {
    respond = () =>
      reply(503, {
        ok: false,
        error: { code: 'service_guard_unavailable', message: '守护服务不可用（未配置或当前平台不支持）' },
      })
    await mount()
    expect(h.alerts.some((a) => String(a.message) === '服务管理不可用')).toBe(true)
    // 提示须指引 Windows 守护（vf_service_guard）与 Linux 平台边界。
    expect(h.texts.some((x) => x.includes('vf_service_guard'))).toBe(true)
    expect(h.texts.some((x) => x.includes('Linux'))).toBe(true)
    for (const id of ['service-start', 'service-stop', 'service-restart']) {
      expect(buttonByTestId(id).disabled, `${id} 应处于禁用态`).toBe(true)
    }
    expect(fetchCalls.map((c) => c.method)).toEqual(['GET'])
    // 即使绕过 DOM disabled 直接触发回调，也不得发 POST 或打开确认框。
    await click('service-stop')
    await click('service-restart')
    await click('service-start')
    expect(fetchCalls.filter((c) => c.method === 'POST')).toHaveLength(0)
    expect(openModal()).toBeUndefined()
  })

  it('④ 操作进行中按钮禁用且防连点，成功后用返回快照更新状态', async () => {
    let status: ServiceStatus = { ...runningStatus, health: 'stopped', pid: 0 }
    let resolveStart: ((r: Response) => void) | null = null
    respond = (call) => {
      if (call.method === 'GET') return reply(200, { ok: true, data: status })
      if (call.url.endsWith('/api/v1/service/start')) {
        return new Promise<Response>((resolve) => {
          resolveStart = resolve
        })
      }
      throw new Error(`unexpected ${call.method} ${call.url}`)
    }
    await mount()
    expect(latestTag()).toBe('stopped')

    // 连续同步触发两次启动：busy 锁同步生效，仅允许 1 次 POST。
    const startBtn = buttonByTestId('service-start')
    await act(async () => {
      const p1 = startBtn.onClick?.()
      const p2 = startBtn.onClick?.()
      await Promise.all([p1, p2])
    })
    await act(async () => {})
    expect(fetchCalls.filter((c) => c.method === 'POST')).toHaveLength(1)
    for (const id of ['service-start', 'service-stop', 'service-restart']) {
      expect(buttonByTestId(id).disabled, `${id} 应在操作进行中禁用`).toBe(true)
    }
    expect(buttonByTestId('service-start').loading).toBe(true)
    // busy 期间刷新也须禁用并短路，避免旧 GET 响应乱序覆盖刚更新的快照。
    expect(buttonByTestId('service-refresh').disabled, '操作进行中应禁用刷新').toBe(true)
    const getsWhileBusy = fetchCalls.filter((c) => c.method === 'GET').length
    await click('service-refresh')
    expect(fetchCalls.filter((c) => c.method === 'GET').length).toBe(getsWhileBusy)

    // 补全 start 响应：状态切换为 running（PID 更新），按钮恢复可用。
    const started: ServiceStatus = { ...status, health: 'running', pid: 5555, uptime_ms: 1000 }
    status = started
    await act(async () => {
      resolveStart!(reply(200, { ok: true, data: started }))
    })
    await flush()
    expect(latestTag()).toBe('running')
    expect(descValue('进程 PID')).toBe('5555')
    expect(descValue('运行时长')).toBe('00:01')
    expect(h.messageSuccess).toHaveBeenCalled()
    expect(buttonByTestId('service-start').disabled).toBe(false)
  })

  it('⑤ 非 503 的加载失败显示错误信息与重试，重试成功后渲染状态', async () => {
    let fail = true
    respond = () =>
      fail
        ? reply(500, { ok: false, error: { code: 'http_error', message: '后端内部错误' } })
        : reply(200, { ok: true, data: runningStatus })
    await mount()
    expect(h.alerts.some((a) => String(a.message) === '加载服务状态失败')).toBe(true)
    expect(h.texts.some((x) => x.includes('后端内部错误'))).toBe(true)
    expect(buttonByTestId('service-start').disabled).toBe(true)

    fail = false
    await click('service-retry')
    expect(fetchCalls.filter((c) => c.method === 'GET')).toHaveLength(2)
    expect(latestTag()).toBe('running')
    expect(buttonByTestId('service-start').disabled).toBe(false)
  })

  it('⑥ 操作返回 503 service_guard_unavailable 时转为不可用并禁用按钮', async () => {
    respond = (call) =>
      call.method === 'GET'
        ? reply(200, { ok: true, data: runningStatus })
        : reply(503, {
            ok: false,
            error: { code: 'service_guard_unavailable', message: '守护已下线' },
          })
    await mount()
    await click('service-start')
    await flush()
    expect(h.messageError).toHaveBeenCalled()
    expect(String(h.messageError.mock.calls.at(-1)?.[0] ?? '')).toContain('vf_service_guard')
    for (const id of ['service-start', 'service-stop', 'service-restart']) {
      expect(buttonByTestId(id).disabled, `${id} 应在 503 后禁用`).toBe(true)
    }
    expect(h.alerts.some((a) => String(a.message) === '服务管理不可用')).toBe(true)
  })
})
