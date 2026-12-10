import { Button, Result } from 'antd'
import { Component } from 'react'
import type { ErrorInfo, ReactNode } from 'react'

import { useI18n } from '../i18n'

interface Props { children: ReactNode }
interface State { hasError: boolean; error: Error | null }

// 错误边界是类组件，无法直接使用 Hook；回退界面抽成函数组件以接入 useI18n。
function ErrorFallback({ error, onReload }: { error: Error | null; onReload: () => void }) {
  const { t } = useI18n()
  return (
    <Result
      status="error"
      title={t('errorBoundary.title')}
      subTitle={error?.message ?? t('errorBoundary.unknown')}
      extra={
        <Button type="primary" onClick={onReload}>
          {t('errorBoundary.reload')}
        </Button>
      }
    />
  )
}

export class ErrorBoundary extends Component<Props, State> {
  state: State = { hasError: false, error: null }

  static getDerivedStateFromError(error: Error): State {
    return { hasError: true, error }
  }

  componentDidCatch(error: Error, info: ErrorInfo) {
    console.error('[ErrorBoundary]', error, info.componentStack)
  }

  render() {
    if (this.state.hasError) {
      return (
        <ErrorFallback
          error={this.state.error}
          onReload={() => {
            this.setState({ hasError: false, error: null })
            window.location.reload()
          }}
        />
      )
    }
    return this.props.children
  }
}
