import { useCallback, useEffect, useState } from 'react'

import { useAppStore } from '../state/AppStore'
import zhCN, { type Dict, type TKey } from './zh-CN'

export type { Dict, TKey }

export type Language = 'zh-CN' | 'en-US'
export type TranslateVars = Record<string, string | number>
export type Translate = (key: TKey, vars?: TranslateVars) => string

// 纯函数：给定词典与键返回文案，并把 `{name}` 占位符替换为变量值。
// 词典本身由 zh-CN.ts 定义键集合，en-US.ts 以 Dict 类型逐键约束（缺键/多键是编译错误）。
export function translate(dict: Dict, key: TKey, vars?: TranslateVars): string {
  let text: string = dict[key] ?? key
  if (vars) {
    for (const [name, value] of Object.entries(vars)) {
      text = text.split(`{${name}}`).join(String(value))
    }
  }
  return text
}

// 按 `prefs.language` 选用词典：中文词典静态引入（默认语言、首屏即中文），
// 英文词典动态加载，避免把两份完整词典同时打进首屏主包（M4-4 预算约束）。
// 语言切换时英文包到达前短暂保持旧词典；加载失败安全回退中文。
export function useI18n(): { t: Translate; language: Language } {
  const { prefs } = useAppStore()
  const language: Language = prefs?.language === 'en-US' ? 'en-US' : 'zh-CN'
  const [dict, setDict] = useState<Dict>(zhCN)

  useEffect(() => {
    if (language !== 'en-US') {
      setDict(zhCN)
      return
    }
    let cancelled = false
    import('./en-US')
      .then((m) => {
        if (!cancelled) setDict(m.default)
      })
      .catch(() => {
        // 语言包加载失败时保持中文，不影响功能。
      })
    return () => {
      cancelled = true
    }
  }, [language])

  // t 仅随词典变化（useCallback）：供 useEffect 依赖使用，避免每次渲染产生新函数
  // 导致依赖 t 的请求 effect 无限重跑。
  const t = useCallback<Translate>((key, vars) => translate(dict, key, vars), [dict])

  return { t, language }
}
