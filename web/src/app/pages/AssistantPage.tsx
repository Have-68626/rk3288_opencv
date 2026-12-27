import { Space, Typography } from 'antd'

import { AssistantNodesPanel } from './AssistantNodesPanel'
import { AssistantPolicyPanel } from './AssistantPolicyPanel'
import { AssistantTodosPanel } from './AssistantTodosPanel'
import { AssistantTokensPanel } from './AssistantTokensPanel'
import { useI18n } from '../i18n'

// A5-1：桌面助手管理页（#/assistant，路由级懒加载分包，禁止顶层静态导入本页）。
export function AssistantPage() {
  const { t } = useI18n()
  return (
    <Space direction="vertical" size={16} style={{ width: '100%' }}>
      <Typography.Title level={4} style={{ margin: 0 }}>
        {t('assistant.title')}
      </Typography.Title>
      <Typography.Paragraph type="secondary" style={{ margin: 0 }}>
        {t('assistant.description')}
      </Typography.Paragraph>
      <AssistantNodesPanel />
      <AssistantTodosPanel />
      <AssistantPolicyPanel />
      <AssistantTokensPanel />
    </Space>
  )
}
