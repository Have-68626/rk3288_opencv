// Task W2-4（W-04）：服务管理页（#/service）E2E mock 冒烟。
//
// 与 app.cy.ts / persons.cy.ts 同口径：只验证浏览器 UI 行为，不依赖真实后端。
// 覆盖任务卡验收：侧栏进入 #/service 并展示守护/引擎状态字段、停止与重启的二次确认
// （取消不发 POST、确认仅发 1 次并更新状态）、503 service_guard_unavailable 降级。
import * as settingsFixture from '../fixtures/settings.json'

type ServiceStatus = {
  pid: number
  port: number
  version: string
  uptime_ms: number
  last_exit_reason: string
  health: string
  restart_count: number
  next_restart_delay_ms: number
  bound_port: number
}

const baseStatus: ServiceStatus = {
  pid: 4242,
  port: 8080,
  version: 'v1.2.3-test',
  uptime_ms: 93000,
  last_exit_reason: '',
  health: 'running',
  restart_count: 0,
  next_restart_delay_ms: 0,
  bound_port: 5174,
}

function serveBootstrap() {
  // 未单独声明的 API 明确隔离，避免 CI 意外依赖本机 8080 后端。
  cy.intercept('/api/**', {
    statusCode: 503,
    body: { ok: false, error: { code: 'unavailable', message: 'mock 未提供此端点' } },
  })
  cy.intercept('GET', '/api/v1/health', {
    body: {
      ok: true,
      data: { name: 'rk_wcfr', port: 8080, configStatus: 'ok', status: 'ok', availableFeatures: [] },
    },
  })
  cy.intercept('GET', '/api/v1/settings', { body: { ok: true, data: settingsFixture } })
}

const visibleModal = () => cy.get('.ant-modal:visible')

describe('服务管理页（#/service，mock 冒烟）', () => {
  beforeEach(serveBootstrap)

  it('从侧栏进入服务管理页并展示守护/引擎状态字段', () => {
    cy.intercept('GET', '/api/v1/service/status', {
      body: { ok: true, data: baseStatus },
    }).as('serviceStatus')

    cy.visit('/#/home')
    cy.contains('.ant-menu-item', '服务管理').click()
    cy.hash().should('eq', '#/service')
    cy.wait('@serviceStatus')

    // 用字段专用 data-testid 精确定位，避免端口 8080 被顶栏 health 的同值文本误满足。
    cy.get('[data-testid="service-health"]').should('have.text', 'running')
    cy.get('[data-testid="service-pid"]').should('have.text', '4242')
    cy.get('[data-testid="service-port"]').should('have.text', '8080')
    cy.get('[data-testid="service-bound-port"]').should('have.text', '5174')
    cy.get('[data-testid="service-version"]').should('have.text', 'v1.2.3-test')
    // 93000ms 格式化为 01:33（mm:ss）。
    cy.get('[data-testid="service-uptime"]').should('have.text', '01:33')
  })

  it('停止与重启必须二次确认：取消不发 POST，确认仅发 1 次并更新状态', () => {
    let status: ServiceStatus = { ...baseStatus }
    cy.intercept('GET', '/api/v1/service/status', (req) =>
      req.reply({ body: { ok: true, data: status } }),
    ).as('serviceStatus')
    cy.intercept('POST', '/api/v1/service/stop', (req) => {
      status = { ...status, health: 'stopped', pid: 0 }
      req.reply({ body: { ok: true, data: status } })
    }).as('serviceStop')
    cy.intercept('POST', '/api/v1/service/restart', (req) => {
      status = { ...status, health: 'running', pid: 4242, restart_count: status.restart_count + 1 }
      req.reply({ body: { ok: true, data: status } })
    }).as('serviceRestart')

    cy.visit('/#/service')
    cy.wait('@serviceStatus')
    cy.get('[data-testid="service-health"]').should('have.text', 'running')
    // 开发模式入口启用 React StrictMode，挂载 effect 会执行两次；先等待两次初始 GET 都完成
    // 再取基线，避免第二次 GET 晚于基线读取造成计数抖动（后续只断言「确认操作不额外重发 GET」）。
    cy.get('@serviceStatus.all').should((calls) => {
      expect((calls as unknown[]).length, '等待 StrictMode 双挂载的两次初始 GET').to.be.at.least(2)
    })
    let statusGetsBefore = 0
    cy.get('@serviceStatus.all').then((calls) => {
      statusGetsBefore = (calls as unknown[]).length
    })

    // 停止：点击仅打开确认弹窗；点击取消不发 POST。
    cy.get('[data-testid="service-stop"]').click()
    visibleModal().should('exist').contains('确认停止引擎')
    visibleModal().contains('button', /取\s*消/).click()
    cy.get('@serviceStop.all').should('have.length', 0)

    // 停止：确认后仅发 1 次 POST，页面状态更新为 stopped（由 POST 返回快照驱动）。
    cy.get('[data-testid="service-stop"]').click()
    visibleModal().contains('button', /确认停止/).click()
    cy.wait('@serviceStop')
    cy.get('@serviceStop.all').should('have.length', 1)
    cy.get('[data-testid="service-health"]').should('have.text', 'stopped')
    // 状态由 POST 返回体更新，不额外重发 GET。
    // 注意：断言放在 then 内读取运行期变量，避免 should('eq', statusGetsBefore) 在命令创建时被提前求值。
    cy.get('@serviceStatus.all').then((calls) => {
      expect((calls as unknown[]).length, '确认操作不应额外重发状态 GET').to.eq(statusGetsBefore)
    })

    // 重启：取消不发 POST。
    cy.get('[data-testid="service-restart"]').click()
    visibleModal().should('exist').contains('确认重启引擎')
    visibleModal().contains('button', /取\s*消/).click()
    cy.get('@serviceRestart.all').should('have.length', 0)

    // 重启：确认后仅发 1 次 POST，状态恢复 running。
    cy.get('[data-testid="service-restart"]').click()
    visibleModal().contains('button', /确认重启/).click()
    cy.wait('@serviceRestart')
    cy.get('@serviceRestart.all').should('have.length', 1)
    cy.get('[data-testid="service-health"]').should('have.text', 'running')
  })

  it('守护不可用（503 service_guard_unavailable）显示可读提示并禁用操作按钮', () => {
    cy.intercept('GET', '/api/v1/service/status', {
      statusCode: 503,
      body: {
        ok: false,
        error: {
          code: 'service_guard_unavailable',
          message: '守护服务不可用（未配置或当前平台不支持）',
        },
      },
    }).as('serviceUnavailable')

    cy.visit('/#/service')
    cy.wait('@serviceUnavailable')
    cy.contains('服务管理不可用').should('exist')
    cy.contains('vf_service_guard').should('exist')
    cy.contains('Linux').should('exist')
    cy.get('[data-testid="service-start"]').should('be.disabled')
    cy.get('[data-testid="service-stop"]').should('be.disabled')
    cy.get('[data-testid="service-restart"]').should('be.disabled')
  })
})
