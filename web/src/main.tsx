import { StrictMode } from 'react'
import { createRoot } from 'react-dom/client'
import { message } from 'antd'
import 'antd/dist/reset.css'
import './styles/global.css'
import App from './App'
import { setNotify } from './app/state/AppStore'

// notify 适配器必须在首帧渲染**之前**注册：SplashPage 的 useEffect 先于父组件 App 的 useEffect
// 触发（React 子先于父），若仍放在 App 渲染体内/effect 里，启动页首帧的提示会落到默认 no-op。
// 单元测试不执行本入口文件（Vitest 直接渲染 App），默认 no-op 语义保持不变。
setNotify({
  loading: (msg: string) => message.loading(msg, 0),
  success: (msg: string) => message.success(msg),
  error: (msg: string) => message.error(msg),
})

createRoot(document.getElementById('root')!).render(
  <StrictMode>
    <App />
  </StrictMode>,
)
