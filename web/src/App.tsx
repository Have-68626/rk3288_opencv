import { lazy, Suspense, useEffect, useMemo, useState } from 'react'
import { ConfigProvider, Spin, theme } from 'antd'
import type { Locale } from 'antd/es/locale'
import { HashRouter, Navigate, Route, Routes } from 'react-router-dom'

import { SplashPage } from './app/pages/SplashPage'
import { AppStoreProvider, useAppStore } from './app/state/AppStore'
import { ErrorBoundary } from './app/ui/ErrorBoundary'
import { MainLayout } from './app/ui/MainLayout'

// 路由懒加载（Q-CQ-B08-011 拆包）：
// 非首屏页面按路由拆成独立 chunk，主 chunk 控制在批准预算 600KB raw 内。
// 页面文件为 named export，经 then 映射为 default 以满足 React.lazy 要求。
// SplashPage 保持静态导入：首屏立即渲染，不享受懒加载收益。
const HomePage = lazy(() =>
  import('./app/pages/HomePage').then((m) => ({ default: m.HomePage })),
)
const PreviewPage = lazy(() =>
  import('./app/pages/PreviewPage').then((m) => ({ default: m.PreviewPage })),
)
const SettingsPage = lazy(() =>
  import('./app/pages/SettingsPage').then((m) => ({ default: m.SettingsPage })),
)
const FacesPage = lazy(() =>
  import('./app/pages/FacesPage').then((m) => ({ default: m.FacesPage })),
)
// M4-3c：人员库为独立懒加载页面（与当前帧快照 FacesPage 物理隔离）。
const PersonsPage = lazy(() =>
  import('./app/pages/PersonsPage').then((m) => ({ default: m.PersonsPage })),
)
// A5-1：桌面助手管理页为独立懒加载分包，不进入首屏 eager 预算。
const AssistantPage = lazy(() =>
  import('./app/pages/AssistantPage').then((m) => ({ default: m.AssistantPage })),
)
// W2-4：服务管理页为独立懒加载分包，不进入首屏 eager 预算。
const ServicePage = lazy(() =>
  import('./app/pages/ServicePage').then((m) => ({ default: m.ServicePage })),
)

// 首帧占位 locale：antd 的 ConfigProvider 仅在 locale 为 truthy 时才插入
// LocaleProvider。若这里从 undefined 起步，异步语言包到达时子节点类型切换会让
// HashRouter/SplashPage 整棵重挂载（did ref 重置、settings 双发）。
// locale.locale 为空串时 antd useLocale 原生回退 en_US，且不引入额外语言包。
const EMPTY_LOCALE = { locale: '' } as Locale

// 懒加载 fallback：全屏居中 antd Spin（避免白屏闪烁）
function RouteFallback() {
  return (
    <div
      style={{
        display: 'flex',
        alignItems: 'center',
        justifyContent: 'center',
        height: '100vh',
      }}
    >
      <Spin size="large" />
    </div>
  )
}

function AntdAndRouteRoot() {
  return (
    <ErrorBoundary>
      <AntdAndRouteInner />
    </ErrorBoundary>
  )
}

function AntdAndRouteInner() {
  const { prefs } = useAppStore()
  // antd locale 动态加载：顶层静态 import 会把 en_US/zh_CN 两份语言包都钉进首屏 chunk。
  // 用预加载 + 取消门：语言快速切换时，迟到的旧语言结果不得覆盖新选择。
  const [locale, setLocale] = useState<Locale>(EMPTY_LOCALE)

  useEffect(() => {
    let cancelled = false
    const load = prefs.language === 'en-US'
      ? import('antd/locale/en_US')
      : import('antd/locale/zh_CN')
    load
      .then((m) => {
        if (!cancelled) setLocale(m.default)
      })
      .catch(() => {
        // 语言包加载失败时保持 antd 默认（英文）locale，不影响功能。
      })
    return () => {
      cancelled = true
    }
  }, [prefs.language])

  const resolvedThemeMode =
    prefs.theme === 'system'
      ? window.matchMedia?.('(prefers-color-scheme: dark)')?.matches
        ? 'dark'
        : 'light'
      : prefs.theme

  // 路由子树与主题/locale 无关：用 useMemo 固定元素身份，使 locale 异步到达时 React 直接
  // bail out、不重渲染整个路由树（首屏 SplashPage 的挂载/渲染次数保持稳定，路由回归用例按此计数）。
  const routedApp = useMemo(
    () => (
      <HashRouter>
        <Suspense fallback={<RouteFallback />}>
          <Routes>
            {/* 启动页：负责加载偏好/拉取后端 settings，并按“启动页”跳转 */}
            <Route path="/" element={<SplashPage />} />

            {/* 主框架：侧边栏/顶部栏/内容区 */}
            <Route element={<MainLayout />}>
              <Route path="/home" element={<HomePage />} />
              <Route path="/preview" element={<PreviewPage />} />
              <Route path="/faces" element={<FacesPage />} />
              <Route path="/persons" element={<PersonsPage />} />
              <Route path="/assistant" element={<AssistantPage />} />
              <Route path="/service" element={<ServicePage />} />
              <Route path="/settings" element={<SettingsPage />} />
            </Route>

            <Route path="*" element={<Navigate to="/" replace />} />
          </Routes>
        </Suspense>
      </HashRouter>
    ),
    [],
  )

  return (
    <ConfigProvider
      locale={locale}
      theme={{
        algorithm:
          resolvedThemeMode === 'dark'
            ? theme.darkAlgorithm
            : theme.defaultAlgorithm,
      }}
    >
      {routedApp}
    </ConfigProvider>
  )
}

export default function App() {
  return (
    <AppStoreProvider>
      <AntdAndRouteRoot />
    </AppStoreProvider>
  )
}
