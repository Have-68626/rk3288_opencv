// M4-4：中英词典契约测试。
//
// 判别点：
//   ① zh-CN 与 en-US 的键集合必须**完全相同**（对象层运行时核对；编译期由 en-US.ts 的
//      `const enUS: Dict` 约束，本用例是第二道防线）；
//   ② 所有文案非空（避免 "存在键但显示空白"）；
//   ③ translate() 的 `{name}` 插值在两个词典上都生效；
//   ④ 关键导航文案中英文确实不同（防止词典复制错位）。
import { describe, expect, it } from 'vitest'

import zhCN from '../zh-CN'
import enUS from '../en-US'
import { translate } from '../index'

describe('i18n 词典', () => {
  it('① zh-CN 与 en-US 键集合完全相等', () => {
    expect(Object.keys(enUS).sort()).toEqual(Object.keys(zhCN).sort())
  })

  it('② 所有文案非空', () => {
    for (const [key, value] of Object.entries(zhCN)) {
      expect(value.trim(), `zh-CN 键 ${key} 为空`).not.toBe('')
    }
    for (const [key, value] of Object.entries(enUS)) {
      expect(value.trim(), `en-US 键 ${key} 为空`).not.toBe('')
    }
  })

  it('③ translate 替换 {name} 占位符（中英均生效）', () => {
    expect(translate(zhCN, 'splash.connectionStatus', { status: 'ok' })).toBe('连接状态：ok')
    expect(translate(enUS, 'splash.connectionStatus', { status: 'ok' })).toBe(
      'Connection status: ok',
    )
    expect(translate(enUS, 'persons.deleteTitle', { id: 'alice' })).toBe(
      'Delete person alice? This cannot be undone',
    )
  })

  it('④ 关键导航文案中英文不同（防止词典错位复制）', () => {
    expect(enUS['nav.home']).not.toBe(zhCN['nav.home'])
    expect(enUS['nav.persons']).not.toBe(zhCN['nav.persons'])
    expect(enUS['common.retry']).not.toBe(zhCN['common.retry'])
  })
})
