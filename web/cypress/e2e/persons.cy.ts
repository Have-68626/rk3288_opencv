// M4-3c：人员库页面（#/persons）E2E mock 冒烟。
//
// 与 app.cy.ts 同口径：本文件只验证浏览器 UI 行为，不承担真实 Windows 后端联调。
// 覆盖任务卡验收：列表展示、删除二次确认（取消不删）、重命名成功与 409 冲突、
// 空值与同值校验、加载错误与空列表。
import * as settingsFixture from '../fixtures/settings.json'

type Person = { personId: string; sampleCount: number; updatedAtMs: number }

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

// antd 会在 body 末尾预创建隐藏的 popover/modal 容器；`:visible` 只命中最上层的可见浮层。
const visiblePopconfirm = () => cy.get('.ant-popconfirm:visible')
const visibleModal = () => cy.get('.ant-modal:visible')

describe('人员库（#/persons，mock 冒烟）', () => {
  beforeEach(serveBootstrap)

  it('列表展示、删除经二次确认、重命名冲突提示且保留原行', () => {
    let persons: Person[] = [
      { personId: 'alice', sampleCount: 2, updatedAtMs: 1700000000000 },
      { personId: 'bob', sampleCount: 1, updatedAtMs: 1700000100000 },
    ]
    cy.intercept('GET', '/api/v1/persons', (req) =>
      req.reply({ body: { ok: true, data: { persons } } }),
    ).as('listPersons')
    cy.intercept('DELETE', '/api/v1/persons/alice', (req) => {
      persons = persons.filter((p) => p.personId !== 'alice')
      req.reply({ body: { ok: true, data: {} } })
    }).as('deletePerson')
    cy.intercept('PATCH', '/api/v1/persons/bob', {
      statusCode: 409,
      body: { ok: false, error: { code: 'person_conflict', message: '新人员 ID 已存在' } },
    }).as('renamePerson')

    cy.visit('/#/persons')
    cy.wait('@listPersons')
    cy.contains('tr', 'alice').should('exist')
    cy.contains('tr', 'bob').should('exist')

    // 删除：先打开确认框，确认后才发 DELETE。
    // antd 会给两个汉字的按钮插入空格（「删 除」），故用正则匹配。
    cy.contains('tr', 'alice').contains('button', /删\s*除/).click()
    visiblePopconfirm().contains('button', /删\s*除/).click()
    cy.wait('@deletePerson')
    cy.contains('tr', 'alice').should('not.exist')
    cy.contains('tr', 'bob').should('exist')

    // 重命名冲突：409 提示出现，且 bob 行仍在表格中（不丢表）。
    cy.contains('tr', 'bob').contains('button', '重命名').click()
    visibleModal().find('input').clear().type('alice')
    visibleModal().contains('button', '重命名').click()
    cy.wait('@renamePerson')
    cy.contains('新人员 ID 已存在').should('exist')
    cy.contains('tr', 'bob').should('exist')
  })

  it('取消删除不发请求；空值/同值不提交；重命名成功刷新为新 ID', () => {
    let persons: Person[] = [
      { personId: 'alice', sampleCount: 2, updatedAtMs: 1700000000000 },
      { personId: 'bob', sampleCount: 1, updatedAtMs: 1700000100000 },
    ]
    cy.intercept('GET', '/api/v1/persons', (req) =>
      req.reply({ body: { ok: true, data: { persons } } }),
    ).as('listPersons')
    cy.intercept('DELETE', '/api/v1/persons/*', (req) => {
      persons = persons.filter((p) => !req.url.endsWith(p.personId))
      req.reply({ body: { ok: true, data: {} } })
    }).as('deletePerson')
    cy.intercept('PATCH', '/api/v1/persons/bob', (req) => {
      const body = req.body as { newPersonId: string }
      persons = persons.map((p) => (p.personId === 'bob' ? { ...p, personId: body.newPersonId } : p))
      req.reply({ body: { ok: true, data: {} } })
    }).as('renamePerson')

    cy.visit('/#/persons')
    cy.wait('@listPersons')

    // 取消删除：确认框点「取消」，不得发出 DELETE。
    cy.contains('tr', 'alice').contains('button', /删\s*除/).click()
    visiblePopconfirm().contains('button', /取\s*消/).click()
    cy.get('@deletePerson.all').should('have.length', 0)
    cy.contains('tr', 'alice').should('exist')

    // 空值与同值：给出提示且不提交 PATCH。
    cy.contains('tr', 'bob').contains('button', '重命名').click()
    visibleModal().find('input').clear()
    visibleModal().contains('button', '重命名').click()
    cy.contains('新人员 ID 不能为空或与旧值相同').should('exist')
    visibleModal().find('input').clear().type('bob')
    visibleModal().contains('button', '重命名').click()
    cy.get('@renamePerson.all').should('have.length', 0)

    // 成功重命名：表格刷新为新 ID。
    visibleModal().find('input').clear().type('carol')
    visibleModal().contains('button', '重命名').click()
    cy.wait('@renamePerson')
    cy.contains('tr', 'carol').should('exist')
    cy.contains('tr', 'bob').should('not.exist')
  })

  it('加载错误显示原因与重试；空列表显示空态', () => {
    cy.intercept('GET', '/api/v1/persons', {
      statusCode: 503,
      body: { ok: false, error: { code: 'unavailable', message: 'mock 后端暂不可用' } },
    }).as('personsError')
    cy.visit('/#/persons')
    cy.wait('@personsError')
    cy.contains('人员库不可用').should('exist')
    cy.contains('mock 后端暂不可用').should('exist')

    cy.intercept('GET', '/api/v1/persons', {
      body: { ok: true, data: { persons: [] } },
    }).as('personsEmpty')
    cy.contains('button', '重试').click()
    cy.wait('@personsEmpty')
    cy.contains('人脸库中暂无人员').should('exist')
  })
})
