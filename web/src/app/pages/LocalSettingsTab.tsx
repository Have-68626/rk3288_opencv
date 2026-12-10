import { DeleteOutlined, SaveOutlined } from '@ant-design/icons'
import {
  Alert,
  Button,
  Card,
  Collapse,
  Form,
  Input,
  InputNumber,
  Select,
  Space,
  message,
} from 'antd'
import { useEffect, useState } from 'react'

import { useAppStore } from '../state/AppStore'
import { clearApiToken, getApiToken, setApiToken } from '../state/prefs'
import { useI18n } from '../i18n'

type LocalFormModel = {
  theme: 'system' | 'light' | 'dark'
  language: 'zh-CN' | 'en-US'
  startPage: 'home' | 'preview' | 'settings'
  apiTimeoutMs: number
  logLevel: 'silent' | 'error' | 'warn' | 'info' | 'debug'
  cacheStrategy: 'no-cache' | 'memory-30s' | 'local-5m'
}

export function LocalSettingsTab() {
  const { prefs, setPrefs } = useAppStore()
  const { t } = useI18n()
  const [localForm] = Form.useForm<LocalFormModel>()

  // 后端 Bearer Token 独立于 LocalPrefs：凭据用显式“保存/清除”，
  // 避免像其他偏好那样击键实时写入——那会存下输入到一半的 token。
  // useState(getApiToken)：getApiToken 作为惰性初始化器，挂载时读取 localStorage。
  const [apiTokenDraft, setApiTokenDraft] = useState(getApiToken)
  const [tokenSaved, setTokenSaved] = useState(() => getApiToken() !== '')

  const handleSaveToken = () => {
    const next = apiTokenDraft.trim()
    if (!next) {
      // 空值等价于清除：回到兼容模式（后端未启用鉴权时无感）
      clearApiToken()
      setTokenSaved(false)
      message.info(t('local.tokenClearedCompat'))
      return
    }
    setApiToken(next)
    setTokenSaved(true)
    message.success(t('local.tokenSaved'))
  }

  const handleClearToken = () => {
    clearApiToken()
    setApiTokenDraft('')
    setTokenSaved(false)
    message.info(t('local.tokenCleared'))
  }

  // 本地设置：用 onValuesChange 实时生效（减少"点保存但忘了"的坑）
  useEffect(() => {
    localForm.setFieldsValue({
      theme: prefs.theme,
      language: prefs.language,
      startPage: prefs.startPage,
      apiTimeoutMs: prefs.apiTimeoutMs,
      logLevel: prefs.logLevel,
      cacheStrategy: prefs.cacheStrategy,
    })
  }, [localForm, prefs])

  return (
    <Space direction="vertical" size={16} style={{ width: '100%' }}>
      <Card title={t('local.cardTitle')}>
        <Form
          form={localForm}
          layout="vertical"
          onValuesChange={(_: Partial<LocalFormModel>, all: LocalFormModel) => {
            setPrefs(all)
          }}
        >
          <Collapse
            defaultActiveKey={['basic']}
            items={[
              {
                key: 'basic',
                label: t('local.basic'),
                children: (
                  <Space direction="vertical" size={12} style={{ width: '100%' }}>
                    <Form.Item label={t('local.theme')} name="theme">
                      <Select
                        options={[
                          { value: 'system', label: t('local.themeSystem') },
                          { value: 'light', label: t('local.themeLight') },
                          { value: 'dark', label: t('local.themeDark') },
                        ]}
                      />
                    </Form.Item>
                    {/* M4-4：全站双语已落地，原「English 仅切换组件库语言」的限制提示移除。 */}
                    <Form.Item label={t('local.language')} name="language">
                      <Select
                        options={[
                          { value: 'zh-CN', label: t('local.languageZh') },
                          { value: 'en-US', label: t('local.languageEn') },
                        ]}
                      />
                    </Form.Item>
                    <Form.Item
                      label={t('local.startPage')}
                      name="startPage"
                      tooltip={t('local.startPageTooltip')}
                    >
                      <Select
                        options={[
                          { value: 'home', label: t('local.startHome') },
                          { value: 'preview', label: t('local.startPreview') },
                          { value: 'settings', label: t('local.startSettings') },
                        ]}
                      />
                    </Form.Item>
                  </Space>
                ),
              },
              {
                key: 'advanced',
                label: t('local.advanced'),
                children: (
                  <Space direction="vertical" size={12} style={{ width: '100%' }}>
                    <Form.Item
                      label={t('local.apiTimeout')}
                      name="apiTimeoutMs"
                      tooltip={t('local.apiTimeoutTooltip')}
                    >
                      <InputNumber min={500} max={120000} style={{ width: '100%' }} />
                    </Form.Item>
                    <Form.Item
                      label={t('local.logLevel')}
                      name="logLevel"
                      tooltip={t('local.logLevelTooltip')}
                    >
                      <Select
                        options={[
                          { value: 'silent', label: t('local.logSilent') },
                          { value: 'error', label: t('local.logError') },
                          { value: 'warn', label: t('local.logWarn') },
                          { value: 'info', label: t('local.logInfo') },
                          { value: 'debug', label: t('local.logDebug') },
                        ]}
                      />
                    </Form.Item>
                    <Form.Item
                      label={t('local.cache')}
                      name="cacheStrategy"
                      tooltip={t('local.cacheTooltip')}
                    >
                      <Select
                        options={[
                          { value: 'no-cache', label: t('local.cacheNone') },
                          { value: 'memory-30s', label: t('local.cacheMemory') },
                          { value: 'local-5m', label: t('local.cacheLocal') },
                        ]}
                      />
                    </Form.Item>
                  </Space>
                ),
              },
            ]}
          />
        </Form>
      </Card>

      <Card title={t('local.authCard')}>
        <Space direction="vertical" size={12} style={{ width: '100%' }}>
          <Form layout="vertical">
            <Form.Item label={t('local.bearer')} extra={t('local.bearerExtra')}>
              <Input.Password
                value={apiTokenDraft}
                onChange={(e) => setApiTokenDraft(e.target.value)}
                placeholder={t('local.bearerPlaceholder')}
                autoComplete="off"
              />
            </Form.Item>
            <Space>
              <Button type="primary" icon={<SaveOutlined />} onClick={handleSaveToken}>
                {t('local.saveToken')}
              </Button>
              <Button danger icon={<DeleteOutlined />} onClick={handleClearToken} disabled={!tokenSaved}>
                {t('local.clearToken')}
              </Button>
            </Space>
          </Form>
          {tokenSaved && (
            <Alert type="success" showIcon message={t('local.authEnabled')} />
          )}
        </Space>
      </Card>

      <Alert
        type="info"
        showIcon
        message={t('local.noteTitle')}
        description={t('local.note')}
      />
    </Space>
  )
}
