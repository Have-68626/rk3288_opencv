import { ReloadOutlined } from '@ant-design/icons'
import { Alert, Button, Card, Descriptions, Space, Typography } from 'antd'

import { useAppStore } from '../state/AppStore'
import { useI18n } from '../i18n'

export function HomePage() {
  const { prefs, serverSettings, refreshServerSettings } = useAppStore()
  const { t } = useI18n()
  const isLoading = serverSettings.status === 'loading'

  const handleRefresh = async () => {
    await refreshServerSettings()
  }

  return (
    <Space direction="vertical" size={16} style={{ width: '100%' }}>
      <Card>
        <Typography.Title level={4} style={{ marginTop: 0 }}>
          {t('home.title')}
        </Typography.Title>
        <Typography.Paragraph style={{ marginBottom: 0 }}>
          {t('home.description')}
        </Typography.Paragraph>
      </Card>

      {serverSettings.status === 'error' ? (
        <Alert
          type="error"
          showIcon
          message={t('home.settingsUnavailable')}
          action={
            <Button
              size="small"
              type="primary"
              icon={<ReloadOutlined />}
              onClick={handleRefresh}
              loading={isLoading}
            >
              {t('home.retry')}
            </Button>
          }
          description={
            <>
              <div>{serverSettings.error.message}</div>
              {serverSettings.error.details?.length ? (
                <div style={{ marginTop: 8 }}>
                  <Typography.Text type="secondary">{t('common.details')}</Typography.Text>
                  <ul style={{ margin: '4px 0 0 18px' }}>
                    {serverSettings.error.details.map((d, i) => (
                      <li key={i}>{d}</li>
                    ))}
                  </ul>
                </div>
              ) : null}
            </>
          }
        />
      ) : null}

      <Card title={t('home.prefsCard')}>
        <Descriptions column={1} size="small">
          <Descriptions.Item label={t('home.theme')}>{prefs.theme}</Descriptions.Item>
          <Descriptions.Item label={t('home.language')}>{prefs.language}</Descriptions.Item>
          <Descriptions.Item label={t('home.startPage')}>{prefs.startPage}</Descriptions.Item>
          <Descriptions.Item label={t('home.apiTimeout')}>{prefs.apiTimeoutMs}</Descriptions.Item>
          <Descriptions.Item label={t('home.logLevel')}>{prefs.logLevel}</Descriptions.Item>
          <Descriptions.Item label={t('home.cacheStrategy')}>{prefs.cacheStrategy}</Descriptions.Item>
        </Descriptions>
      </Card>

      <Card
        title={t('home.serverSummary')}
        extra={
          <Button
            icon={<ReloadOutlined />}
            onClick={handleRefresh}
            loading={isLoading}
          >
            {t('layout.refreshSettings')}
          </Button>
        }
      >
        {serverSettings.data ? (
          <Descriptions column={1} size="small">
            <Descriptions.Item label="schemaVersion">
              {serverSettings.data.schemaVersion}
            </Descriptions.Item>
            <Descriptions.Item label={t('home.httpPort')}>
              {serverSettings.data.http?.port}
            </Descriptions.Item>
            <Descriptions.Item label={t('home.cameraResolution')}>
              {serverSettings.data.camera?.width}×{serverSettings.data.camera?.height} @
              {serverSettings.data.camera?.fps}fps
            </Descriptions.Item>
            <Descriptions.Item label={t('home.logDir')}>
              {serverSettings.data.log?.logDir}
            </Descriptions.Item>
          </Descriptions>
        ) : (
          <Typography.Text type="secondary">{t('home.notLoaded')}</Typography.Text>
        )}
      </Card>
    </Space>
  )
}
