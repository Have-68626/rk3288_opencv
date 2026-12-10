import { ArrowRightOutlined, ReloadOutlined } from '@ant-design/icons'
import { Button, Result, Space, Spin, Tooltip, Typography } from 'antd'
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
        background:
          'radial-gradient(1200px 500px at 40% 0%, rgba(24,144,255,0.25), transparent 60%), #0b1220',
      }}
    >
      <div style={{ width: 720, maxWidth: '100%' }}>
        <Typography.Title style={{ color: 'rgba(255,255,255,0.92)', marginTop: 0 }}>
          {t('splash.title')}
        </Typography.Title>
        <Typography.Paragraph style={{ color: 'rgba(255,255,255,0.72)' }}>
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
              <Typography.Text style={{ color: 'rgba(255,255,255,0.72)' }}>
                {t('splash.connectionStatus', { status: serverSettings.status })}
              </Typography.Text>
            </Space>
          </div>
        )}
      </div>
    </div>
  )
}

