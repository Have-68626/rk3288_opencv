// Task W3-1（W-01）：启动页（SplashPage）明暗主题 token 对比度单测。
//
// 环境：node（本仓未装 jsdom），沿用 MainLayout.test.tsx / PersonsPage.test.tsx 的
// 「最小 DOM + createRoot + 模块 mock」范式。antd 组件以探针替换并记录 props；
// `theme.useToken` 按测试切换的明/暗模式返回对应 token 对象，借此断言 SplashPage 的
// 背景/标题/正文/状态文字全部来自主题 token（不再硬编码 #0b1220 与固定白色文字）。
//
// 被钉住的语义（对应任务卡 W3-1 / W-01 验收）：
//   ① 明暗两套 token 下，根容器背景由 colorPrimaryBg 渐变 + colorBgLayout 组成，
//      标题用 colorText，正文/状态文字用 colorTextSecondary（无固定色字面量）；
//   ② 明暗模式下实际渲染的颜色不同（跟随 token，而非固定值）；
//   ③ 两套 token 下 SplashPage 实际使用的文字颜色对背景色的 WCAG 对比度 >= 4.5；
//   ④ error 态保留 Result（warning）、重试/离线继续按钮与既有跳转逻辑；
//      loading 态保留 Spin 与连接状态文案。
import { act } from 'react'
import { createRoot, type Root } from 'react-dom/client'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'

import { defaultPrefs } from '../../state/prefs'
import type { ServerSettingsState } from '../../state/AppStore'

type Token = {
  colorBgBase: string
  colorBgLayout: string
  colorPrimaryBg: string
  colorText: string
  colorTextSecondary: string
  colorPrimary: string
  colorPrimaryHover: string
  // W3-3：错误态局部 ConfigProvider 用更深的激活主色 + 白字保证主按钮/默认按钮 hover 对比度 >= 4.5。
  colorPrimaryActive: string
  colorTextLightSolid: string
  colorBgContainer: string
}

// 探针 + 可变持有者：vi.hoisted 使这些 spy 与测试 token 可在 vi.mock 工厂（被提升到文件顶部）里引用。
const h = vi.hoisted(() => ({
  // 当前主题模式：antd 的 theme.useToken 据此返回浅色/深色 token。
  mode: 'light' as 'light' | 'dark',
  // 两套测试用 token（取自 antd 默认浅色/深色算法的典型值，用于证明组件颜色随 token 改变）。
  tokens: {
    // 夹具值取自 antd theme.getDesignToken 的浅色/深色真实派生值（只作 mock 探针输入；
    // 实际渲染出的 computed style 由 Cypress app.cy.ts 在真实浏览器中复核）。
    light: {
      colorBgBase: '#fff',
      colorBgLayout: '#f5f5f5',
      colorPrimaryBg: '#e6f4ff',
      colorText: 'rgba(0, 0, 0, 0.88)',
      colorTextSecondary: 'rgba(0, 0, 0, 0.65)',
      colorPrimary: '#1677ff',
      colorPrimaryHover: '#4096ff',
      colorPrimaryActive: '#0958d9',
      colorTextLightSolid: '#ffffff',
      colorBgContainer: '#ffffff',
    },
    dark: {
      colorBgBase: '#000',
      colorBgLayout: '#000000',
      colorPrimaryBg: '#15325b',
      colorText: 'rgba(255, 255, 255, 0.85)',
      colorTextSecondary: 'rgba(255, 255, 255, 0.65)',
      colorPrimary: '#1668dc',
      colorPrimaryHover: '#3c89e8',
      colorPrimaryActive: '#1554ad',
      colorTextLightSolid: '#ffffff',
      colorBgContainer: '#141414',
    },
  },
  // 被测组件从 useAppStore() 读到的对象；各用例在挂载前写值。
  store: null as unknown,
  navigate: vi.fn(),
  refresh: vi.fn(),
  // antd 探针：记录每次渲染的 props（末次即最终显示内容）。
  result: vi.fn(),
  configProvider: vi.fn(),
  title: vi.fn(),
  paragraph: vi.fn(),
  text: vi.fn(),
  spin: vi.fn(),
  button: vi.fn(),
  tooltip: vi.fn(),
  // 最小 DOM 创建过的宿主元素：用于读取根容器实际的 style（含 background）。
  elements: [] as Array<Record<string, unknown>>,
}))

// SplashPage 只消费 prefs / serverSettings / refreshServerSettings。
vi.mock('../../state/AppStore', () => ({
  useAppStore: () => h.store,
}))

// SplashPage 只调用 useNavigate；此处无需真实 Router 上下文。
vi.mock('react-router-dom', () => ({
  useNavigate: () => h.navigate,
}))

// i18n 以 key + 参数原样返回：文案断言不依赖真实词典，且能验证参数透传（如连接状态）。
vi.mock('../../i18n', () => ({
  useI18n: () => ({
    t: (key: string, vars?: Record<string, unknown>) =>
      vars ? `${key}:${Object.values(vars).join(',')}` : key,
  }),
}))

vi.mock('@ant-design/icons', () => ({
  ArrowRightOutlined: () => null,
  ReloadOutlined: () => null,
}))

// antd 重组件在无 jsdom 环境不可渲染：探针记录 props，同时尽量透传 children 以便驱动交互回调。
vi.mock('antd', async () => {
  const React = await import('react')
  type AnyProps = Record<string, unknown>
  const Title = (props: AnyProps) => {
    h.title(props)
    return props.children as never
  }
  const Paragraph = (props: AnyProps) => {
    h.paragraph(props)
    return props.children as never
  }
  const Text = (props: AnyProps) => {
    h.text(props)
    return props.children as never
  }
  const Result = (props: AnyProps) => {
    h.result(props)
    // 仅渲染 extra（按钮区），使按钮探针可被触发；不模拟 antd 自身的主题配色。
    return props.extra as never
  }
  const Button = (props: AnyProps) => {
    h.button(props)
    return props.children as never
  }
  const Tooltip = (props: AnyProps) => {
    h.tooltip(props)
    return props.children as never
  }
  const Spin = (props: AnyProps) => {
    h.spin(props)
    return null
  }
  const ConfigProvider = (props: AnyProps) => {
    h.configProvider(props)
    return props.children as never
  }
  const Space = (props: AnyProps) => {
    return React.createElement(React.Fragment, null, props.children as never)
  }
  return {
    Button,
    ConfigProvider,
    Result,
    Space,
    Spin,
    Tooltip,
    Typography: { Title, Paragraph, Text },
    theme: {
      // 关键：token 由当前主题模式决定（浅色/深色两套），组件必须使用它们而不是固定色。
      useToken: () => ({ token: h.mode === 'dark' ? h.tokens.dark : h.tokens.light }),
    },
  }
})

// ⚠️ import 组件必须在 vi.mock 声明之后（vi.mock 会被提升，此处仅为可读性）。
import { SplashPage } from '../SplashPage'

const loadingSettings: ServerSettingsState = {
  status: 'loading',
}

const erroredSettings: ServerSettingsState = {
  status: 'error',
  error: { code: 'x', message: '后端不可达' } as unknown as Extract<
    ServerSettingsState,
    { status: 'error' }
  >['error'],
}

// node 环境无 DOM：提供 createRoot 所需的最小容器/全局（不引入 jsdom 依赖，沿用既有范式）。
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
    createElement: () => {
      const el = element()
      // React 渲染宿主元素时会写 style（如根容器的 background），记录下来供断言读取。
      h.elements.push(el)
      return el
    },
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

async function mount(mode: 'light' | 'dark', serverSettings: ServerSettingsState) {
  h.mode = mode
  h.store = {
    prefs: { ...defaultPrefs },
    serverSettings,
    refreshServerSettings: h.refresh,
  }
  const env = installMinimalDom()
  const r = createRoot(env.makeContainer() as unknown as Element)
  root = r
  await act(async () => {
    r.render(<SplashPage />)
  })
  // 冲刷 useEffect 里 refreshServerSettings(...).then(...) 的 Promise 回调。
  await act(async () => {})
  await act(async () => {})
}

async function unmount() {
  if (root) {
    await act(async () => {
      root!.unmount()
    })
    root = null
  }
}

function tokenOf(mode: 'light' | 'dark'): Token {
  return h.tokens[mode]
}

type StyleProbe = { style?: Record<string, unknown>; children?: unknown }

function lastProps(fn: { mock: { calls: unknown[][] } }): Record<string, unknown> | undefined {
  return fn.mock.calls.at(-1)?.[0] as Record<string, unknown> | undefined
}

// 读取 SplashPage 实际渲染出的背景与文字颜色。
function captureStyles() {
  // 根容器是唯一带 background style 的宿主元素（径向渐变 + 布局底色）。
  // 同一用例内可能多次挂载（如先浅后深），故取**最后一次**挂载创建的根元素。
  const rootEl = h.elements
    .filter((el) => {
      const style = el.style as Record<string, unknown> | undefined
      return typeof style?.background === 'string'
    })
    .at(-1)
  const background = String((rootEl?.style as Record<string, unknown> | undefined)?.background ?? '')
  const title = lastProps(h.title) as StyleProbe | undefined
  const paragraph = lastProps(h.paragraph) as StyleProbe | undefined
  const status = lastProps(h.text) as StyleProbe | undefined
  return {
    background,
    titleColor: String(title?.style?.color ?? ''),
    paragraphColor: String(paragraph?.style?.color ?? ''),
    statusColor: String(status?.style?.color ?? ''),
  }
}

// 归一化颜色字符串（去空白、小写），用于「不得残留固定色字面量」的稳健断言。
function normalize(s: string) {
  return s.replace(/\s+/g, '').toLowerCase()
}

// —— WCAG 2.x 对比度纯函数（测试内提供，不引新依赖） ——
// 支持 #rgb/#rrggbb 与 rgb()/rgba()；rgba 文字色先按 alpha 与不透明背景色合成，
// 因为 antd 的 colorText/colorTextSecondary 在浅/深主题里都是半透明色。
type Rgba = { r: number; g: number; b: number; a: number }

function parseColor(input: string): Rgba {
  const s = input.trim().toLowerCase()
  if (s.startsWith('#')) {
    const hex = s.slice(1)
    const full = hex.length === 3 ? hex.split('').map((c) => c + c).join('') : hex
    return {
      r: parseInt(full.slice(0, 2), 16),
      g: parseInt(full.slice(2, 4), 16),
      b: parseInt(full.slice(4, 6), 16),
      a: 1,
    }
  }
  const m = s.match(/^rgba?\(([^)]+)\)$/)
  if (!m) throw new Error(`无法解析颜色：${input}`)
  const parts = m[1].split(',').map((p) => Number(p.trim()))
  return { r: parts[0], g: parts[1], b: parts[2], a: parts.length > 3 ? parts[3] : 1 }
}

function compositeOver(fg: Rgba, bg: Rgba): Rgba {
  return {
    r: fg.r * fg.a + bg.r * (1 - fg.a),
    g: fg.g * fg.a + bg.g * (1 - fg.a),
    b: fg.b * fg.a + bg.b * (1 - fg.a),
    a: 1,
  }
}

function channelToLinear(c255: number) {
  const c = c255 / 255
  return c <= 0.04045 ? c / 12.92 : ((c + 0.055) / 1.055) ** 2.4
}

function relativeLuminance(c: Rgba) {
  return (
    0.2126 * channelToLinear(c.r) +
    0.7152 * channelToLinear(c.g) +
    0.0722 * channelToLinear(c.b)
  )
}

function contrastRatio(foreground: string, background: string) {
  const bg = parseColor(background)
  const fg = compositeOver(parseColor(foreground), bg)
  const l1 = relativeLuminance(fg)
  const l2 = relativeLuminance(bg)
  const hi = Math.max(l1, l2)
  const lo = Math.min(l1, l2)
  return (hi + 0.05) / (lo + 0.05)
}

beforeEach(() => {
  h.mode = 'light'
  h.store = null
  h.navigate.mockReset()
  h.refresh.mockReset()
  // 默认返回 false：挂载时的静默刷新不跳转，便于停在启动页断言。
  h.refresh.mockResolvedValue(false)
  h.result.mockReset()
  h.configProvider.mockReset()
  h.title.mockReset()
  h.paragraph.mockReset()
  h.text.mockReset()
  h.spin.mockReset()
  h.button.mockReset()
  h.tooltip.mockReset()
  h.elements.length = 0
})

afterEach(async () => {
  await unmount()
  cleanupGlobals()
})

describe.each(['light', 'dark'] as const)('SplashPage 主题 token 跟随（%s 模式）', (mode) => {
  it('loading 态：根背景由 colorPrimaryBg 渐变 + colorBgLayout 组成，标题/正文/状态文字取自 token，无硬编码固定色', async () => {
    await mount(mode, loadingSettings)
    const token = tokenOf(mode)
    const styles = captureStyles()

    // 背景：径向渐变用主色淡底 + 布局底色；不得残留旧硬编码 #0b1220。
    expect(styles.background).toContain(token.colorPrimaryBg)
    expect(styles.background).toContain(token.colorBgLayout)
    expect(styles.background.toLowerCase()).not.toContain('#0b1220')

    // 标题用 colorText；正文与状态文字用 colorTextSecondary。
    expect(styles.titleColor).toBe(token.colorText)
    expect(styles.paragraphColor).toBe(token.colorTextSecondary)
    expect(styles.statusColor).toBe(token.colorTextSecondary)

    // 不得残留旧版固定白色文字字面量（0.92 / 0.72）。
    const allTextColors = normalize(
      [styles.titleColor, styles.paragraphColor, styles.statusColor].join('|'),
    )
    expect(allTextColors).not.toContain('rgba(255,255,255,0.92)')
    expect(allTextColors).not.toContain('rgba(255,255,255,0.72)')

    // loading 态仍显示 Spin 与连接状态文案（参数 status 透传）。
    expect(h.spin.mock.calls.length).toBeGreaterThanOrEqual(1)
    const statusText = lastProps(h.text) as StyleProbe | undefined
    expect(String(statusText?.children)).toContain('splash.connectionStatus')
    expect(String(statusText?.children)).toContain('loading')
    // 挂载时静默刷新返回 false ⇒ 不自动跳转。
    expect(h.navigate).not.toHaveBeenCalled()
  })

  it('error 态：保留 Result(warning)、重试与离线继续按钮，且颜色沿用当前主题 token', async () => {
    await mount(mode, erroredSettings)
    const token = tokenOf(mode)
    const styles = captureStyles()

    // 主文案与标题仍跟随 token（与 loading 态一致）。
    expect(styles.titleColor).toBe(token.colorText)
    expect(styles.paragraphColor).toBe(token.colorTextSecondary)

    const result = lastProps(h.result) as
      | { status?: unknown; title?: unknown; subTitle?: unknown; style?: unknown; extra?: unknown }
      | undefined
    expect(result, 'error 态应渲染 Result').toBeTruthy()
    expect(result?.status).toBe('warning')
    expect(result?.title).toBe('splash.loadFailed')
    expect(result?.subTitle).toBe('后端不可达')
    // 不额外覆盖 Result 的固定颜色样式（交给 antd 自带主题 token 渲染）。
    expect(result?.style).toBeUndefined()

    // W3-3（W-01 审校 I-1）：错误态由局部 ConfigProvider 按主题分别覆写 token（仍为运行时 token 派生），
    // 让 antd Result 副标题、主按钮默认/hover、默认按钮 hover 在明/暗主题下都达到 WCAG AA 4.5。
    const cp = lastProps(h.configProvider) as
      | {
          theme?: {
            token?: Record<string, unknown>
            components?: { Button?: Record<string, unknown> }
          }
        }
      | undefined
    const themedToken = cp?.theme?.token
    const buttonTheme = cp?.theme?.components?.Button
    expect(themedToken, 'error 态应局部覆写主题 token').toBeTruthy()
    expect(buttonTheme, 'error 态应局部覆写 Button 组件 token').toBeTruthy()
    expect(themedToken?.colorTextDescription).toBe(token.colorTextSecondary)
    expect(themedToken?.colorTextTertiary).toBe(token.colorTextSecondary)
    // 两主题均把主按钮 hover 底色指向激活主色；默认按钮 hover 文字显式覆写：
    // light 用 colorPrimaryActive；dark 必须显式传外层原生 colorPrimaryHover（若省略，
    // antd 会回落到已覆写的 colorPrimaryHover=#1554ad，对 #141414 只剩 2.55）。
    expect(buttonTheme?.colorPrimaryHover).toBe(token.colorPrimaryActive)
    if (mode === 'light') {
      expect(themedToken?.colorPrimary).toBe(token.colorPrimaryActive)
      expect(buttonTheme?.defaultHoverColor).toBe(token.colorPrimaryActive)
      expect(buttonTheme?.defaultActiveColor).toBe(token.colorPrimaryActive)
    } else {
      expect(themedToken?.colorPrimary).toBeUndefined()
      expect(buttonTheme?.defaultHoverColor).toBe(token.colorPrimaryHover)
      expect(buttonTheme?.defaultActiveColor).toBe(token.colorPrimaryHover)
    }
    // 以下对比度按 mock 真实 token 值计算；实际渲染色以 Cypress 计算样式断言为准。
    expect(
      contrastRatio(token.colorTextSecondary, token.colorBgLayout),
      `${mode} 副标题 token 对比度`,
    ).toBeGreaterThanOrEqual(4.5)
    // 主按钮默认态：light 因覆写 seed colorPrimary 用 colorPrimaryActive；dark 保持默认 colorPrimary。
    const primaryDefaultBg = mode === 'dark' ? token.colorPrimary : token.colorPrimaryActive
    expect(
      contrastRatio(token.colorTextLightSolid, primaryDefaultBg),
      `${mode} 主按钮默认态 token 对比度`,
    ).toBeGreaterThanOrEqual(4.5)
    // 主按钮 hover：两主题均用 Button.colorPrimaryHover = token.colorPrimaryActive。
    expect(
      contrastRatio(token.colorTextLightSolid, token.colorPrimaryActive),
      `${mode} 主按钮 hover token 对比度`,
    ).toBeGreaterThanOrEqual(4.5)
    // 默认按钮 hover：按 ConfigProvider 实际传入的 defaultHoverColor（不是回落值）计算对比度；
    // dark 为外层 colorPrimaryHover（#3c89e8 on #141414 = 5.21），light 为 colorPrimaryActive。
    expect(buttonTheme?.defaultHoverColor, '必须显式指定 defaultHoverColor').toBeTruthy()
    const defaultHoverColor = String(buttonTheme?.defaultHoverColor)
    expect(
      contrastRatio(defaultHoverColor, token.colorBgContainer),
      `${mode} 默认按钮 hover token 对比度`,
    ).toBeGreaterThanOrEqual(4.5)
    // 默认按钮 active 同样显式指定：dark 避免 antd 原生 #1554ad on #141414（2.55）。
    expect(buttonTheme?.defaultActiveColor, '必须显式指定 defaultActiveColor').toBeTruthy()
    expect(
      contrastRatio(String(buttonTheme?.defaultActiveColor), token.colorBgContainer),
      `${mode} 默认按钮 active token 对比度`,
    ).toBeGreaterThanOrEqual(4.5)

    // 两个操作按钮：主按钮（重试）与普通按钮（离线继续），且 Tooltip 保留离线提示。
    const buttons = h.button.mock.calls.map(
      (c) => c[0] as { type?: unknown; style?: unknown; onClick?: () => unknown },
    )
    const retry = buttons.find((b) => b.type === 'primary')
    const offline = buttons.find((b) => b.type !== 'primary')
    expect(retry, '应存在重试按钮').toBeTruthy()
    expect(offline, '应存在离线继续按钮').toBeTruthy()
    expect(retry?.style).toBeUndefined()
    expect(offline?.style).toBeUndefined()
    const tooltip = lastProps(h.tooltip) as { title?: unknown } | undefined
    expect(tooltip?.title).toBe('splash.offlineHint')
  })
})

describe('SplashPage 明暗主题差异与对比度（W-01）', () => {
  it('浅色与深色模式下实际渲染的背景/标题/正文/状态文字颜色互不相同（跟随 token 而非固定值）', async () => {
    await mount('light', loadingSettings)
    const light = captureStyles()
    await unmount()

    await mount('dark', loadingSettings)
    const dark = captureStyles()

    const lightToken = tokenOf('light')
    const darkToken = tokenOf('dark')
    expect(light.background).not.toBe(dark.background)
    expect(light.titleColor).not.toBe(dark.titleColor)
    expect(light.paragraphColor).not.toBe(dark.paragraphColor)
    expect(light.statusColor).not.toBe(dark.statusColor)

    // 且各自等于对应主题 token（证明颜色确实来自 token）。
    expect(light.titleColor).toBe(lightToken.colorText)
    expect(dark.titleColor).toBe(darkToken.colorText)
    expect(light.paragraphColor).toBe(lightToken.colorTextSecondary)
    expect(dark.paragraphColor).toBe(darkToken.colorTextSecondary)
  })

  it('浅色与深色下 SplashPage 实际使用的文字颜色对布局背景色的 WCAG 对比度均 >= 4.5', async () => {
    // 纯函数自检（阴性/阳性对照：纯黑对纯白应恰为 21）。
    expect(contrastRatio('#000000', '#ffffff')).toBeCloseTo(21, 5)
    expect(contrastRatio('#ffffff', '#000000')).toBeCloseTo(21, 5)
    // 阴性对照：旧版固定白色 0.72 叠在浅色底（#f5f5f5）上对比度远低于 4.5，说明该断言有判别力。
    expect(contrastRatio('rgba(255,255,255,0.72)', '#f5f5f5')).toBeLessThan(4.5)
    // 阴性对照：antd 默认 Result 副标题（alpha 0.45）与 light 默认主按钮（白字 on #1677ff）
    // 正是 W3-3 真实浏览器复核发现的不达标色，纯函数应能判出 < 4.5。
    expect(contrastRatio('rgba(0,0,0,0.45)', '#f5f5f5')).toBeLessThan(4.5)
    expect(contrastRatio('rgba(255,255,255,0.45)', '#000000')).toBeLessThan(4.5)
    expect(contrastRatio('rgb(255,255,255)', '#1677ff')).toBeLessThan(4.5)

    for (const mode of ['light', 'dark'] as const) {
      await mount(mode, loadingSettings)
      const styles = captureStyles()
      const bg = tokenOf(mode).colorBgLayout
      expect(
        contrastRatio(styles.titleColor, bg),
        `${mode} 标题 colorText 对比度`,
      ).toBeGreaterThanOrEqual(4.5)
      expect(
        contrastRatio(styles.paragraphColor, bg),
        `${mode} 正文 colorTextSecondary 对比度`,
      ).toBeGreaterThanOrEqual(4.5)
      expect(
        contrastRatio(styles.statusColor, bg),
        `${mode} 状态文字 colorTextSecondary 对比度`,
      ).toBeGreaterThanOrEqual(4.5)
      await unmount()
    }
  })

  it('error 态按钮交互：重试会重新拉取设置并在成功后跳转；离线继续直接跳到起始页', async () => {
    await mount('light', erroredSettings)
    const buttons = h.button.mock.calls.map(
      (c) => c[0] as { type?: unknown; onClick?: () => unknown },
    )
    const retry = buttons.find((b) => b.type === 'primary')!
    const offline = buttons.find((b) => b.type !== 'primary')!

    // 离线继续：直接以 replace 跳到 prefs.startPage（默认 home）。
    await act(async () => {
      await offline.onClick?.()
    })
    expect(h.navigate).toHaveBeenCalledWith('/home', { replace: true })

    // 重试：重新拉取设置；成功后按 startPage 跳转。
    h.navigate.mockClear()
    h.refresh.mockResolvedValue(true)
    const callsBefore = h.refresh.mock.calls.length
    await act(async () => {
      await retry.onClick?.()
    })
    expect(h.refresh.mock.calls.length).toBe(callsBefore + 1)
    expect(h.navigate).toHaveBeenCalledWith('/home', { replace: true })
  })
})
