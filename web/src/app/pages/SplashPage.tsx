import { ArrowRightOutlined, ReloadOutlined } from '@ant-design/icons'
import { Button, ConfigProvider, Result, Space, Spin, Tooltip, Typography, theme } from 'antd'
import { useEffect, useRef } from 'react'
import { useNavigate } from 'react-router-dom'

import { useAppStore } from '../state/AppStore'
import { useI18n } from '../i18n'

function startPageToRoute(startPage: 'home' | 'preview' | 'settings') {
  if (startPage === 'settings') return '/settings'
  if (startPage === 'preview') return '/preview'
  return '/home'
}

// 依据运行时 colorBgBase 判断当前是否暗色主题：antd darkAlgorithm 将 seed colorBgBase 派生为
// 黑色、light 为白色；解析 #rgb/#rrggbb/rgb() 通道后按亮度判断，不依赖 CSS-in-JS 的哈希类名。
// 前提：当前 App 只切换 theme.algorithm（不自定义 colorBgBase），故 light 为 #fff、dark 为 #000；
// 无法解析的异常值按浅色处理（保守沿用 light 的覆写策略）。
function isDarkBaseColor(colorBgBase: string): boolean {
  const raw = colorBgBase.trim().toLowerCase()
  let channels: [number, number, number] | null = null
  if (raw.startsWith('#')) {
    const hex = raw.slice(1)
    const full = hex.length === 3 ? hex.split('').map((c) => c + c).join('') : hex
    if (/^[0-9a-f]{6}$/.test(full)) {
      channels = [
        parseInt(full.slice(0, 2), 16),
        parseInt(full.slice(2, 4), 16),
        parseInt(full.slice(4, 6), 16),
      ]
    }
  } else {
    const match = raw.match(/^rgba?\(\s*([\d.]+)[,\s]+([\d.]+)[,\s]+([\d.]+)/)
    if (match) channels = [Number(match[1]), Number(match[2]), Number(match[3])]
  }
  if (!channels) return false
  return Math.max(channels[0], channels[1], channels[2]) < 128
}

export function SplashPage() {
  const nav = useNavigate()
  const { prefs, serverSettings, refreshServerSettings } = useAppStore()
  const { t } = useI18n()
  // W3-1（W-01）：启动页此前硬编码深色底与白色文字，浅色主题下文字几乎不可见。
  // 改为全部颜色取自 Ant Design 主题 token（由 App.tsx 的 ConfigProvider 按 prefs.theme 选择
  // defaultAlgorithm / darkAlgorithm），使明暗主题各自保持可读对比度，不再出现固定色字面量。
  const { token } = theme.useToken()
  const darkTheme = isDarkBaseColor(token.colorBgBase)
  const did = useRef(false)

  useEffect(() => {
    if (did.current) return
    did.current = true

    refreshServerSettings({ silent: true }).then((ok) => {
      if (ok) nav(startPageToRoute(prefs.startPage), { replace: true })
    })
  }, [refreshServerSettings, nav, prefs.startPage])

  return (
    <div
      style={{
        height: '100vh',
        display: 'grid',
        placeItems: 'center',
        padding: 16,
        // 背景 = 主题主色淡底（顶部径向渐变）+ 布局底色；两者都随明暗主题切换。
        background: `radial-gradient(1200px 500px at 40% 0%, ${token.colorPrimaryBg}, transparent 60%), ${token.colorBgLayout}`,
      }}
    >
      <div style={{ width: 720, maxWidth: '100%' }}>
        <Typography.Title style={{ color: token.colorText, marginTop: 0 }}>
          {t('splash.title')}
        </Typography.Title>
        <Typography.Paragraph style={{ color: token.colorTextSecondary }}>
          {t('splash.initializing')}
        </Typography.Paragraph>

        {serverSettings.status === 'error' ? (
          // W3-3（W-01 真实浏览器复核 + 审校 I-1）：antd Result 副标题默认取
          // colorTextDescription（= colorTextTertiary，alpha 0.45），明/暗实测仅 3.31 / 4.41
          // （渐变上 3.29 / 3.85），低于 WCAG AA 4.5；light 主按钮默认主色 #1677ff 配白字 4.10。
          // 这里仅局部覆写相关 token（全部取运行时 token，不写死色值，不传 algorithm 以继承外层算法）：
          // - 两主题：副标题改 colorTextSecondary；Button.colorPrimaryHover 指向 colorPrimaryActive，
          //   使主按钮 hover 白字对比达标；
          // - light：额外覆写 seed colorPrimary = colorPrimaryActive（主按钮默认 6.16），默认按钮
          //   hover 文字 defaultHoverColor 也指向它（对白色容器 6.16）；
          // - dark：不覆写 seed colorPrimary（默认主色白字本就 ≥ 4.5），避免整条主色板重派生；
          //   但 antd 会把组件级覆写并入 prepareComponentToken 的输入 token，若省略 defaultHoverColor，
          //   它会回落为已覆写的 colorPrimaryHover（#1554ad，对 #141414 仅 2.55），因此显式传入
          //   外层原生 token.colorPrimaryHover（#3c89e8，5.21）。defaultActiveColor 同理显式指定：
          //   antd dark 原生 active 色 #1554ad 对 #141414 也只有 2.55，这里 dark 复用可读的
          //   colorPrimaryHover（5.21），light 复用 colorPrimaryActive（6.16）。
          <ConfigProvider
            theme={{
              token: {
                colorTextDescription: token.colorTextSecondary,
                colorTextTertiary: token.colorTextSecondary,
                ...(darkTheme ? {} : { colorPrimary: token.colorPrimaryActive }),
              },
              components: {
                Button: {
                  colorPrimaryHover: token.colorPrimaryActive,
                  defaultHoverColor: darkTheme ? token.colorPrimaryHover : token.colorPrimaryActive,
                  defaultActiveColor: darkTheme ? token.colorPrimaryHover : token.colorPrimaryActive,
                },
              },
            }}
          >
            <Result
              status="warning"
              title={t('splash.loadFailed')}
              subTitle={serverSettings.error.message}
              extra={
                <Space>
                  <Button
                    type="primary"
                    icon={<ReloadOutlined />}
                    onClick={async () => {
                      if (await refreshServerSettings()) {
                        nav(startPageToRoute(prefs.startPage), { replace: true })
                      }
                    }}
                    loading={(serverSettings.status as string) === 'loading'}
                  >
                    {t('splash.retry')}
                  </Button>
                  <Tooltip title={t('splash.offlineHint')}>
                    <Button icon={<ArrowRightOutlined />} onClick={() => nav(startPageToRoute(prefs.startPage), { replace: true })}>
                      {t('splash.continueOffline')}
                    </Button>
                  </Tooltip>
                </Space>
              }
            />
          </ConfigProvider>
        ) : (
          <div style={{ padding: '18px 0' }}>
            <Space>
              <Spin />
              <Typography.Text style={{ color: token.colorTextSecondary }}>
                {t('splash.connectionStatus', { status: serverSettings.status })}
              </Typography.Text>
            </Space>
          </div>
        )}
      </div>
    </div>
  )
}

