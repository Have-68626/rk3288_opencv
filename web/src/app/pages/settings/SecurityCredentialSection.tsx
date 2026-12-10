import { Form, Input, InputNumber, Space } from 'antd'

import FlipSwitch from '../../components/FlipSwitch'
import { useI18n } from '../../i18n'

/**
 * 安全凭据段（Task 2.3 起自 ServerSettingsTab 拆出）：上报（Poster）面板内容。
 *
 * <p>本段唯一持「可脱敏凭据」（POST URL）的编辑控件，tooltip 需按 `postUrlMasked` 选择分支；
 * Form 上下文由父级 `&lt;Form&gt;` 提供。
 */
export function SecurityCredentialSection({ postUrlMasked }: { postUrlMasked: boolean }) {
  const { t } = useI18n()
  const enableText = t('common.enable')
  const disableText = t('common.disable')

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Form.Item label={t('section.enable')} name={['poster', 'enable']} valuePropName="checked">
        <FlipSwitch checkedChildren={enableText} unCheckedChildren={disableText} />
      </Form.Item>
      {/* tooltip 两分支的如实口径（两分支的**提交语义已统一**为「空 = 清空」）：
          · 脱敏分支（**生产路径恒走这支**：GET/PUT 的响应体都经 currentRedactedJsonPretty）：
            字段初值 = 哨兵 "***"（不再映射为空串），故「没动它」与「把它删空」在 diffPatch
            眼里不同 ⇒ **删空并保存 = 显式清空该 URL**。提示必须把「清空」这条说清，并告知
            **保存成功后该框当场就会再次显示 "***"**（PUT 响应本身即脱敏，AppStore 用它刷新
            serverSettings.data ⇒ 同步 effect 立即重填；界面因此无法区分「已清空」与「已设置」）；
            **不得**承诺代码做不到的事，也不得把时机说轻（原文写「重新拉取配置时」是**低估**）。
          · 非脱敏分支只在「响应未脱敏」的假想/测试场景可达；那一支里 baseline 持有真值，
            留空同样被提交为空值 ⇒ 与脱敏分支语义一致（旧提示「可留空表示不变更」才是与代码相反的）。 */}
      <Form.Item
        label={t('section.postUrl')}
        name={['poster', 'postUrl']}
        tooltip={
          postUrlMasked
            ? t('section.postUrlTooltipMasked')
            : t('section.postUrlTooltipPlain')
        }
      >
        <Input
          placeholder={
            postUrlMasked
              ? t('section.postUrlPlaceholderMasked')
              : t('section.postUrlPlaceholder')
          }
        />
      </Form.Item>
      <Form.Item label={t('section.throttle')} name={['poster', 'throttleMs']}>
        <InputNumber min={0} max={3600000} style={{ width: '100%' }} />
      </Form.Item>
      <Form.Item label={t('section.backoffMin')} name={['poster', 'backoffMinMs']}>
        <InputNumber min={50} max={3600000} style={{ width: '100%' }} />
      </Form.Item>
      <Form.Item label={t('section.backoffMax')} name={['poster', 'backoffMaxMs']}>
        <InputNumber min={50} max={3600000} style={{ width: '100%' }} />
      </Form.Item>
    </Space>
  )
}
