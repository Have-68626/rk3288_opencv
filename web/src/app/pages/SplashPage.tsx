import { ArrowRightOutlined, ReloadOutlined } from '@ant-design/icons'
import { Button, Result, Space, Spin, Tooltip, Typography, theme } from 'antd'
import { useEffect, useRef } from 'react'
import { useNavigate } from 'react-router-dom'

import { useAppStore } from '../state/AppStore'
import { useI18n } from '../i18n'

function startPageToRoute(startPage: 'home' | 'preview' | 'settings') {
  if (startPage === 'settings') return '/settings'
  if (startPage === 'preview') return '/preview'
  return '/home'
}

export function SplashPage() {
  const nav = useNavigate()
  const { prefs, serverSettings, refreshServerSettings } = useAppStore()
  const { t } = useI18n()
  // W3-1（W-01）：启动页此前硬编码深色底与白色文字，浅色主题下文字几乎不可见。
  // 改为全部颜色取自 Ant Design 主题 token（由 App.tsx 的 ConfigProvider 按 prefs.theme 选择
  // defaultAlgorithm / darkAlgorithm），使明暗主题各自保持可读对比度，不再出现固定色字面量。
  const { token } = theme.useToken()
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

