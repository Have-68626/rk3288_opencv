// MainLayout 顶栏徽标**接线**渲染测试。
//
// 审计点名的缺口（S4 登记）：徽标判据虽已抽为纯函数 `badgeFor` 并有 `badge.test.ts`，
// 但那 3 条只覆盖**纯函数本身**；真正决定行为的接线 —— `MainLayout` 是否真的把 store 里的
// `healthProbe` 连同 `serverSettings.status` 一起喂给 `badgeFor`、并把返回值渲染到顶栏 ——
// 没有任何用例。`App.routes.test.tsx` 把 `MainLayout` **整体 mock 掉**（只让它渲染 `<Outlet/>`），
// 因此接线写错（参数写反、忘了取 `healthProbe`、取了却没用）不会被任何测试变红。
//
// 被钉住的语义（见 MainLayout.tsx 的 `const badge = badgeFor(serverSettings.status, healthProbe)`）：
//   · `healthProbe === false`（最近一次健康检查失败）⇒ 顶栏徽标为「未连接」（**优先于** status）；
//   · `healthProbe === undefined`（尚无判定）⇒ 回落为按 `status` 派生（= 旧行为，启动初期常态）；
//   · `healthProbe === true` ⇒ 回落为按 `status` 派生。
//
// 覆盖边界（如实登记）：本文件既覆盖「单次挂载时的接线」（①②③④⑤⑥），也覆盖
// 「已有实例上 store 的 `healthProbe` 变化 → 重渲染 → 徽标更新」（⑦，全程不 unmount、不重建 root）。
// 但两者都经**被 mock 的** `useAppStore` 驱动：⑦ 走的是 `useSyncExternalStore` 订阅通道，
// 钉住的是「store 值变化 ⇒ 消费者重渲染并重算徽标」这一环；**仍无覆盖**的是
// `AppStoreProvider` 里 `useContext` 的真实 context 订阅链路（谁把 `setHealthProbe` 接进 store、
// `DegradedBanner` 回报 `false` 的实际接线）—— 那属于 provider 侧，不在本文件范围。
//
// 环境：node（本仓未装 jsdom / @testing-library）。沿用 DegradedBanner.test.tsx 与
// App.routes.test.tsx 既有的「最小 DOM + react-dom/client createRoot + act + 模块整体 mock」范式；
// 与 DegradedBanner 的差别在于 MainLayout 额外依赖 react-router-dom，故一并 mock。
// antd 以透传组件替换（Layout/Space/Typography/Button 透传 children，Menu 渲染 null），
// 顶栏 `<Badge>` 挂探针记录每次渲染的 props —— 徽标显示什么即由该探针断言。
import { describe, it, expect, vi, beforeEach, afterEach } from 'vitest'
import { act, type ReactElement } from 'react'
import { createRoot, type Root } from 'react-dom/client'

import type { ServerSettingsState } from '../../state/AppStore'
import { defaultPrefs } from '../../state/prefs'

// 探针 + 可变 store 持有者：vi.hoisted 使这些 spy 可在 vi.mock 工厂（被提升到文件顶部）里引用。
const h = vi.hoisted(() => {
  // 订阅通道：模拟「store 值变化驱动消费者重渲染」。变更时通知监听者，
  // 由被 mock 的 useAppStore（内部 useSyncExternalStore）把通知转成 React 重渲染 ——
  // 是**重渲染**而非重新挂载，正是本轮要钉住的那一环。
  const listeners = new Set<() => void>()
  const storeBox = { current: null as unknown }
  return {
    // 顶栏 <Badge> 每次渲染的 props 记录（末次即最终显示内容）。
    badge: vi.fn(),
    // 侧栏 <Menu> 每次渲染的 props 记录（M4-3c：断言「人员库」导航项与高亮）。
    menu: vi.fn(),
    // W3-1：侧栏 <Sider> 每次渲染的 props 记录（断言受控折叠 props 与 collapsedWidth）。
    sider: vi.fn(),
    // W3-1：品牌区 Typography.Title / Typography.Text 每次渲染的 props 记录
    // （折叠后不得再渲染标题/副标题文字节点）。
    title: vi.fn(),
    text: vi.fn(),
    // W3-1：Tooltip 每次渲染的 props 记录（折叠态紧凑品牌图标的悬停提示）。
    tooltip: vi.fn(),
    // W3-1：最小 DOM 捕获到的 aria-label 取值（折叠态紧凑品牌图标容器的无障碍名）。
    ariaLabels: [] as string[],
    // 当前路由（M4-3c：按 /persons 断言 selectedKeys）。
    locationPath: '/home' as string,
    // 被测组件从 useAppStore() 读到的对象；各用例在挂载前写值。
    storeBox,
    subscribe: (cb: () => void) => {
      listeners.add(cb)
      return () => {
        listeners.delete(cb)
      }
    },
    getSnapshot: () => storeBox.current,
    // 替换 store 值（新引用，令 getSnapshot 结果变化）并通知订阅者。
    setStore: (next: unknown) => {
      storeBox.current = next
      for (const cb of listeners) cb()
    },
  }
})

// MainLayout 只消费 serverSettings / refreshServerSettings / healthProbe。
// 这里替换 useAppStore：不是「每次调用重读一个盒子的静态取值」，而是经 useSyncExternalStore
// 把 store 变更**真正接到** React 的订阅-重渲染链路上（见上方 h 的说明）。
vi.mock('../../state/AppStore', async () => {
  const { useSyncExternalStore } = await import('react')
  return {
    useAppStore: () => useSyncExternalStore(h.subscribe, h.getSnapshot, h.getSnapshot),
  }
})

// DegradedBanner 另有既有单测；本文件聚焦 MainLayout 的**消费端**接线，
// 把它替换为空实现（否则会连带触发 health 轮询与另一套 mock 需求）。
vi.mock('../DegradedBanner', () => ({ DegradedBanner: () => null }))

// MainLayout 用 useNavigate/useLocation/Outlet；此处无需真实 Router 上下文。
vi.mock('react-router-dom', () => ({
  useNavigate: () => () => {},
  useLocation: () => ({ pathname: h.locationPath }),
  Outlet: () => null,
}))

vi.mock('@ant-design/icons', () => ({
  AppstoreOutlined: () => null,
  CloudServerOutlined: () => null,
  // W3-1：桌面助手改用独立图标，补入 mock 清单。
  DesktopOutlined: () => null,
  IdcardOutlined: () => null,
  ReloadOutlined: () => null,
  SettingOutlined: () => null,
  TeamOutlined: () => null,
  VideoCameraOutlined: () => null,
}))

// antd 重组件在无 jsdom 环境不可渲染：透传 children / 空实现。
// <Badge> 被渲染的 props = 顶栏徽标内容，故在 Badge 上挂探针。
vi.mock('antd', () => {
  const passthrough = ({ children }: { children?: unknown }) => children
  // W3-1：Sider 由纯透传改为探针，记录每次渲染的 props（collapsible/collapsed/collapsedWidth/onCollapse），
  // 同时照常渲染 children，既有用例的可视行为保持不变。
  const Sider = (props: { children?: unknown }) => {
    h.sider(props)
    return props.children
  }
  // W3-1：Typography.Title / Text 记录 props 并照常渲染 children（折叠断言据此判断是否还渲染品牌文字）。
  const Title = (props: { children?: unknown }) => {
    h.title(props)
    return props.children
  }
  const Text = (props: { children?: unknown }) => {
    h.text(props)
    return props.children
  }
  // W3-1：Tooltip 记录 props 并透传 children（折叠态品牌图标的提示）。
  const Tooltip = (props: { children?: unknown }) => {
    h.tooltip(props)
    return props.children
  }
  const Layout = Object.assign(passthrough, {
    Header: passthrough,
    Sider,
    Content: passthrough,
  })
  return {
    Badge: (props: unknown) => {
      h.badge(props)
      return null
    },
    Button: passthrough,
    Menu: (props: unknown) => {
      h.menu(props)
      return null
    },
    Space: passthrough,
    Tooltip,
    Layout,
    Typography: { Title, Text },
  }
})

// ⚠️ import 组件必须在 vi.mock 声明之后（vi.mock 会被提升，此处仅为可读性）。
import { AppstoreOutlined, CloudServerOutlined, DesktopOutlined } from '@ant-design/icons'
import { MainLayout } from '../MainLayout'

// store 夹具：默认提供三字段，其余字段不受 MainLayout 消费。
// M4-4：附带 prefs（useI18n 读取 language），默认中文以保持既有中文断言。
function storeWith(
  serverSettings: ServerSettingsState,
  healthProbe: boolean | undefined,
  language: 'zh-CN' | 'en-US' = 'zh-CN',
) {
  return {
    prefs: { ...defaultPrefs, language },
    serverSettings,
    refreshServerSettings: () => Promise.resolve(true),
    healthProbe,
  }
}

const ready: ServerSettingsState = {
  status: 'ready',
  data: { } as unknown as Extract<ServerSettingsState, { status: 'ready' }>['data'],
}
const errored: ServerSettingsState = {
  status: 'error',
  error: { code: 'x', message: '后端不可达' } as unknown as Extract<
    ServerSettingsState,
    { status: 'error' }
  >['error'],
}

// node 环境无 DOM：提供 createRoot 所需的最小容器/全局（不引入 jsdom 依赖，沿用既有范式）。
function installMinimalDom() {
  const noop = () => {}
  const textNode = () => ({
    nodeType: 3,
    textContent: '',
    appendChild: noop,
    removeChild: noop,
    setAttribute: noop,
    addEventListener: noop,
    removeEventListener: noop,
  })
  const documentObj = {
    addEventListener: noop,
    removeEventListener: noop,
    createElement: () => {
      const el: Record<string, unknown> = {
        nodeType: 1,
        tagName: 'DIV',
        namespaceURI: 'http://www.w3.org/1999/xhtml',
        style: {},
        appendChild: noop,
        removeChild: noop,
        // W3-1：捕获 React 通过 setAttribute 写入的 aria-label（折叠态紧凑品牌图标的无障碍名）。
        setAttribute: (name: string, value: string) => {
          if (name === 'aria-label') h.ariaLabels.push(String(value))
        },
        addEventListener: noop,
        removeEventListener: noop,
      }
      return el
    },
    // 透传组件会渲染字符串子节点（如「刷新后端设置」），react-dom 需据此建文本节点。
    createTextNode: textNode,
    createComment: textNode,
  }
  const g = globalThis as unknown as Record<string, unknown>
  g.document = documentObj
  g.IS_REACT_ACT_ENVIRONMENT = true
  g.window = globalThis
  // react-dom 的 getActiveElementDeep 会执行 element instanceof win.HTMLIFrameElement，补空类。
  g.HTMLIFrameElement = class HTMLIFrameElement {}
  return {
    makeContainer: () => ({
      nodeType: 1,
      tagName: 'DIV',
      namespaceURI: 'http://www.w3.org/1999/xhtml',
      ownerDocument: documentObj,
      addEventListener: noop,
      removeEventListener: noop,
      appendChild: noop,
      removeChild: noop,
      insertBefore: noop,
      removeAttribute: noop,
    }),
  }
}

function cleanupGlobals() {
  const g = globalThis as unknown as Record<string, unknown>
  for (const k of ['document', 'window', 'IS_REACT_ACT_ENVIRONMENT', 'HTMLIFrameElement']) {
    delete g[k]
  }
}

// 写 store 后真实渲染 MainLayout，返回 root 与「顶栏 Badge 末次 props」读取器。
// 读取器**每次调用都取最新一次**（而非挂载时快照），以便重渲染用例断言变化后的徽标。
async function mountLayout(
  serverSettings: ServerSettingsState,
  healthProbe: boolean | undefined,
  language: 'zh-CN' | 'en-US' = 'zh-CN',
) {
  h.storeBox.current = storeWith(serverSettings, healthProbe, language)
  const env = installMinimalDom()
  const root = createRoot(env.makeContainer() as unknown as Element)
  await act(async () => {
    root.render(<MainLayout />)
  })
  await act(async () => {})
  return {
    root,
    badge: () =>
      h.badge.mock.calls.at(-1)?.[0] as { status?: unknown; text?: unknown } | undefined,
    // W3-1：Sider 末次渲染的 props 读取器（受控折叠断言用）。
    sider: () => h.sider.mock.calls.at(-1)?.[0] as Record<string, unknown> | undefined,
  }
}

let root: Root | null = null

beforeEach(() => {
  h.badge.mockReset()
  h.menu.mockReset()
  h.sider.mockReset()
  h.title.mockReset()
  h.text.mockReset()
  h.tooltip.mockReset()
  h.ariaLabels.length = 0
  h.locationPath = '/home'
  h.storeBox.current = null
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

describe('MainLayout 顶栏徽标接线（healthProbe 真的被喂给 badgeFor 并显示出来）', () => {
  it('① status=ready 且 healthProbe=false ⇒ 徽标「未连接」（healthProbe 生效，压过 status）', async () => {
    // 这是判别力核心：若接线把 healthProbe 漏掉（例如写死 undefined）或两个实参对调，
    // ready 会被派生为「已连接」，本条立即 RED。
    const m = await mountLayout(ready, false)
    root = m.root
    expect(m.badge(), 'healthProbe=false 时徽标必须降级为「未连接」').toEqual({
      status: 'error',
      text: '未连接',
    })
  })

  it('② status=error 且 healthProbe=false ⇒ 仍「未连接」（健康判定优先）', async () => {
    const m = await mountLayout(errored, false)
    root = m.root
    expect(m.badge()).toEqual({ status: 'error', text: '未连接' })
  })

  it('③ healthProbe=undefined ⇒ 回落为按 status 派生（等价旧行为，不干涉启动初期）', async () => {
    const m = await mountLayout(ready, undefined)
    root = m.root
    expect(m.badge(), 'undefined 不得改变既有 status 派生行为').toEqual({
      status: 'success',
      text: '已连接',
    })
  })

  it('④ healthProbe=undefined 且 status=error ⇒ 派生为「异常」（回落路径覆盖另一状态）', async () => {
    const m = await mountLayout(errored, undefined)
    root = m.root
    expect(m.badge()).toEqual({ status: 'error', text: '异常' })
  })

  it('⑤ healthProbe=true 且 status=ready ⇒「已连接」（健康成功回落 status）', async () => {
    const m = await mountLayout(ready, true)
    root = m.root
    expect(m.badge()).toEqual({ status: 'success', text: '已连接' })
  })

  it('⑥ healthProbe=true 但 status=error ⇒ 回落为「异常」（健康成功也不掩盖 settings 失败）', async () => {
    const m = await mountLayout(errored, true)
    root = m.root
    expect(m.badge()).toEqual({ status: 'error', text: '异常' })
  })
})

// 重渲染（**非重新挂载**）用例：本批修复要解决的是「后端断线后徽标无限期显示已连接」，
// 其成立前提是 store 里 `healthProbe` 变化会驱动已在挂载的 MainLayout 重渲染并重算徽标。
// 上面 6 条每条只挂载一次、且只读挂载时快照，钉不到「变化 → 重渲染 → 徽标更新」这一环。
// 这里通过 store 的订阅通道（h.setStore）触发重渲染，root 全程不 unmount、不重建。
describe('MainLayout 顶栏徽标随 healthProbe 变化重渲染（非重新挂载）', () => {
  it('⑦ healthProbe 由 true 变 false 再变回 true ⇒ 徽标「已连接」→「未连接」→「已连接」', async () => {
    const m = await mountLayout(ready, true)
    root = m.root
    expect(m.badge(), '初始 healthProbe=true 且 ready ⇒ 已连接').toEqual({
      status: 'success',
      text: '已连接',
    })

    // 模拟 DegradedBanner 探到断线后回报 false：仅改 store，不重新挂载。
    await act(async () => {
      h.setStore(storeWith(ready, false))
    })
    expect(m.badge(), 'healthProbe 变 false 后徽标必须重渲染为「未连接」').toEqual({
      status: 'error',
      text: '未连接',
    })

    // 模拟健康恢复：再次改 store，仍不重新挂载。
    await act(async () => {
      h.setStore(storeWith(ready, true))
    })
    expect(m.badge(), 'healthProbe 变回 true 后徽标必须回到「已连接」').toEqual({
      status: 'success',
      text: '已连接',
    })
  })
})

// M4-3c：「人员库」独立导航项与 #/persons 高亮。
describe('MainLayout 侧栏「人员库」导航（M4-3c）', () => {
  it('菜单包含「人员库」项，且 pathname=/persons 时高亮 persons', async () => {
    h.locationPath = '/persons'
    const m = await mountLayout(ready, undefined)
    root = m.root
    const menu = h.menu.mock.calls.at(-1)?.[0] as {
      selectedKeys?: string[]
      items?: Array<{ key?: string; label?: unknown }>
    }
    expect(menu.selectedKeys).toEqual(['persons'])
    const label = menu.items?.find((i) => i.key === 'persons')?.label
    expect(label).toBe('人员库')
    // 既有「人脸结果」仍绑定 faces，不得被人员库挤占。
    expect(menu.items?.find((i) => i.key === 'faces')?.label).toBe('人脸结果')
  })
})

// A5-1：桌面助手独立导航项与 #/assistant 高亮。
describe('MainLayout 侧栏「桌面助手」导航（A5-1）', () => {
  it('菜单包含「桌面助手」项，且 pathname=/assistant 时高亮 assistant', async () => {
    h.locationPath = '/assistant'
    const m = await mountLayout(ready, undefined)
    root = m.root
    const menu = h.menu.mock.calls.at(-1)?.[0] as {
      selectedKeys?: string[]
      items?: Array<{ key?: string; label?: unknown }>
    }
    expect(menu.selectedKeys).toEqual(['assistant'])
    expect(menu.items?.find((i) => i.key === 'assistant')?.label).toBe('桌面助手')
  })
})

// W2-4：「服务管理」独立导航项与 #/service 高亮（排在桌面助手与设置之间）。
describe('MainLayout 侧栏「服务管理」导航（W2-4）', () => {
  it('菜单包含「服务管理」项，且 pathname=/service 时高亮 service', async () => {
    h.locationPath = '/service'
    const m = await mountLayout(ready, undefined)
    root = m.root
    const menu = h.menu.mock.calls.at(-1)?.[0] as {
      selectedKeys?: string[]
      items?: Array<{ key?: string; label?: unknown }>
    }
    expect(menu.selectedKeys).toEqual(['service'])
    const keys = (menu.items ?? []).map((i) => i.key)
    expect(keys).toEqual(['home', 'preview', 'faces', 'persons', 'assistant', 'service', 'settings'])
    expect(menu.items?.find((i) => i.key === 'service')?.label).toBe('服务管理')
    // 既有「设置」仍绑定 settings，不得被服务管理挤占。
    expect(menu.items?.find((i) => i.key === 'settings')?.label).toBe('设置')
  })
})

// M4-4：语言为 en-US 时，侧栏菜单与顶栏徽标渲染英文（动态词典加载后）。
describe('MainLayout 英文渲染（M4-4）', () => {
  it('prefs.language=en-US ⇒ 菜单为英文、徽标为 Connected，且不再出现中文导航文案', async () => {
    h.locationPath = '/home'
    const m = await mountLayout(ready, true, 'en-US')
    root = m.root
    // 英文词典为动态 import：有界轮询至多 2s 等待真实模块加载后重渲染
    // （并行测试下模块导入偶发超过固定 50ms，避免时序抖动）。
    for (let i = 0; i < 200; i += 1) {
      await act(async () => {
        await new Promise((resolve) => setTimeout(resolve, 10))
      })
      const latest = h.menu.mock.calls.at(-1)?.[0] as
        | { items?: Array<{ label?: unknown }> }
        | undefined
      if ((latest?.items ?? []).some((item) => item.label === 'Overview')) {
        break
      }
    }
    const menu = h.menu.mock.calls.at(-1)?.[0] as {
      items?: Array<{ key?: string; label?: unknown }>
    }
    const labels = (menu.items ?? []).map((i) => i.label)
    expect(labels).toEqual(['Overview', 'Preview', 'Face results', 'Person library', 'Desktop assistant', 'Service management', 'Settings'])
    expect(labels).not.toContain('概览')

    const badge = h.badge.mock.calls.at(-1)?.[0] as { text?: unknown }
    expect(badge.text).toBe('Connected')
  })
})

// W3-1（W-02）：侧栏折叠改为受控 state，品牌区随折叠切换为紧凑图标，避免 64px 宽度下逐字换行。
// 既有用例不断言折叠相关 props，这里追加探针断言：Sider 受控 props、品牌文字显隐、aria-label 与 Tooltip。
describe('MainLayout 侧栏受控折叠与品牌区（W3-1）', () => {
  const BRAND_TITLE = 'RK3288 控制台'
  const BRAND_SUBTITLE = '本地 SPA（v1）'

  const childrenOf = (fn: { mock: { calls: unknown[][] } }) =>
    fn.mock.calls.map((c) => (c[0] as { children?: unknown } | undefined)?.children)

  it('初始展开：Sider 为受控折叠（collapsible、collapsed=false、collapsedWidth=64），品牌标题/副标题可见', async () => {
    const m = await mountLayout(ready, undefined)
    root = m.root
    const sider = m.sider() as {
      collapsible?: boolean
      collapsed?: boolean
      collapsedWidth?: number
      onCollapse?: (next: boolean) => void
    }
    expect(sider.collapsible).toBe(true)
    expect(sider.collapsed).toBe(false)
    expect(sider.collapsedWidth).toBe(64)
    expect(typeof sider.onCollapse).toBe('function')
    expect(childrenOf(h.title)).toContain(BRAND_TITLE)
    expect(childrenOf(h.text)).toContain(BRAND_SUBTITLE)
  })

  it('折叠：标题/副标题不再渲染，改为带 aria-label 与 Tooltip 的紧凑品牌图标；再次展开可恢复', async () => {
    const m = await mountLayout(ready, undefined)
    root = m.root
    // 展开态尚未渲染品牌 Tooltip，也没有品牌 aria-label。
    expect(h.tooltip.mock.calls.length).toBe(0)
    expect(h.ariaLabels).not.toContain(BRAND_TITLE)

    // 记录折叠前的渲染批次起点，随后只看折叠后新增的 Title/Text 调用。
    const titleStart = h.title.mock.calls.length
    const textStart = h.text.mock.calls.length
    const tooltipStart = h.tooltip.mock.calls.length
    await act(async () => {
      ;(m.sider() as { onCollapse?: (next: boolean) => void }).onCollapse?.(true)
    })

    const collapsedSider = m.sider() as {
      collapsed?: boolean
      onCollapse?: (next: boolean) => void
    }
    expect(collapsedSider.collapsed).toBe(true)

    // 折叠后不得再渲染品牌标题/副标题文字节点（Title/Text 调用不应增长）。
    expect(h.title.mock.calls.length).toBe(titleStart)
    expect(h.text.mock.calls.length).toBe(textStart)

    // 折叠态渲染了品牌 Tooltip（右侧弹出），且容器带 aria-label 无障碍名。
    expect(h.tooltip.mock.calls.length).toBeGreaterThan(tooltipStart)
    const tooltip = h.tooltip.mock.calls.at(-1)?.[0] as
      | { title?: unknown; placement?: unknown }
      | undefined
    expect(tooltip?.title).toBe(BRAND_TITLE)
    expect(tooltip?.placement).toBe('right')
    expect(h.ariaLabels).toContain(BRAND_TITLE)

    // 再次展开：受控 state 回到 false，品牌标题/副标题重新渲染。
    const titlesBeforeExpand = h.title.mock.calls.length
    const textsBeforeExpand = h.text.mock.calls.length
    await act(async () => {
      collapsedSider.onCollapse?.(false)
    })
    expect((m.sider() as { collapsed?: boolean }).collapsed).toBe(false)
    expect(childrenOf(h.title).slice(titlesBeforeExpand)).toContain(BRAND_TITLE)
    expect(childrenOf(h.text).slice(textsBeforeExpand)).toContain(BRAND_SUBTITLE)
  })
})

// W3-1（W-02）：图标去重 —— 概览/桌面助手/服务管理必须使用互不相同的图标组件。
describe('MainLayout 侧栏图标去重（W3-1）', () => {
  it('home/assistant/service 三个菜单项图标互不相同，且分别为 AppstoreOutlined/DesktopOutlined/CloudServerOutlined', async () => {
    const m = await mountLayout(ready, undefined)
    root = m.root
    const menu = h.menu.mock.calls.at(-1)?.[0] as {
      items?: Array<{ key?: string; icon?: ReactElement }>
    }
    const iconTypeOf = (key: string) => {
      const item = menu.items?.find((i) => i.key === key)
      expect(item?.icon, `${key} 菜单项应有 icon`).toBeTruthy()
      return (item!.icon as ReactElement).type
    }
    const homeType = iconTypeOf('home')
    const assistantType = iconTypeOf('assistant')
    const serviceType = iconTypeOf('service')
    expect(new Set([homeType, assistantType, serviceType]).size).toBe(3)
    expect(homeType).toBe(AppstoreOutlined)
    expect(assistantType).toBe(DesktopOutlined)
    expect(serviceType).toBe(CloudServerOutlined)
  })
})
