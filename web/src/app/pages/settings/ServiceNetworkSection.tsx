import { Form, Input, InputNumber, Space } from 'antd'

import FlipSwitch from '../../components/FlipSwitch'
import { useI18n } from '../../i18n'

/**
 * 服务与网络段（Task 2.3 起自 ServerSettingsTab 拆出）：HTTP 服务与日志面板内容。
 *
 * <p>受控子组件只渲染 panel 内容，Form 上下文由父级 `&lt;Form&gt;` 提供；`section` 决定渲染哪一块，
 * 以便父级 Collapse 的 key/label 保持不变。
 */
export function ServiceNetworkSection({ section }: { section: 'http' | 'log' }) {
  const { t } = useI18n()
  const enableText = t('common.enable')
  const disableText = t('common.disable')
  const writePathHint = t('section.writePathHint')

  if (section === 'http') {
    return (
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Form.Item label={t('section.enable')} name={['http', 'enable']} valuePropName="checked">
          <FlipSwitch checkedChildren={enableText} unCheckedChildren={disableText} />
        </Form.Item>
        <Form.Item label={t('section.port')} name={['http', 'port']}>
          <InputNumber min={1} max={65535} style={{ width: '100%' }} />
        </Form.Item>
      </Space>
    )
  }

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Form.Item label={t('section.logDir')} name={['log', 'logDir']} tooltip={writePathHint}>
        <Input placeholder="storage/win_logs" />
      </Form.Item>
      <Form.Item
        label={t('section.maxFileBytes')}
        name={['log', 'maxFileBytes']}
        tooltip={t('section.maxFileBytesTooltip')}
      >
        <InputNumber min={1024} max={1024 * 1024 * 1024} style={{ width: '100%' }} />
      </Form.Item>
      <Form.Item
        label={t('section.maxRollFiles')}
        name={['log', 'maxRollFiles']}
        tooltip={t('section.maxRollFilesTooltip')}
      >
        <InputNumber min={1} max={1000} style={{ width: '100%' }} />
      </Form.Item>
    </Space>
  )
}
