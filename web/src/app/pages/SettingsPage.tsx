import { Tabs } from 'antd'

import { LocalSettingsTab } from './LocalSettingsTab'
import { ServerSettingsTab } from './ServerSettingsTab'
import { useI18n } from '../i18n'

export function SettingsPage() {
  const { t } = useI18n()
  const items = [
    { key: 'local', label: t('settings.localTab'), children: <LocalSettingsTab /> },
    { key: 'server', label: t('settings.serverTab'), children: <ServerSettingsTab /> },
  ]

  return (
    <Tabs
      items={items}
      defaultActiveKey="local"
      destroyInactiveTabPane={false}
    />
  )
}
