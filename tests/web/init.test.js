import { flushPromises, mount, RouterLinkStub } from '@vue/test-utils'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'

vi.mock('../../src_assets/common/assets/web/locale', () => ({ default: vi.fn() }))

import createI18n from '../../src_assets/common/assets/web/locale'
import { initApp } from '../../src_assets/common/assets/web/init'
import Navbar from '../../src_assets/common/assets/web/Navbar.vue'

/**
 * @brief Create application spies for initialization tests.
 *
 * @return {object} Application with plugin, dependency, and mounting spies.
 */
function appContext() {
  return { use: vi.fn(), provide: vi.fn(), mount: vi.fn() }
}

beforeEach(() => {
  vi.resetAllMocks()
  vi.spyOn(console, 'error').mockImplementation(() => {})
})

afterEach(() => vi.restoreAllMocks())

it('keeps the main links and theme buttons in display order with their icons and labels', async () => {
  vi.stubGlobal('matchMedia', () => ({ matches: false, addEventListener: vi.fn() }))
  localStorage.setItem('theme', 'rose-pine')
  const wrapper = mount(Navbar, {
    attachTo: document.body,
    global: { mocks: { $t: key => key }, stubs: { RouterLink: RouterLinkStub, Notification: true } },
  })
  try {
    const links = wrapper.get('.navbar-nav').findAllComponents(RouterLinkStub)
    expect(links.map(link => link.props('to'))).toEqual(['/', '/pin', '/apps', '/featured', '/config', '/troubleshooting'])
    expect(links.map(link => link.text())).toEqual(['navbar.home', 'navbar.pin', 'navbar.applications',
      'navbar.featured', 'navbar.configuration', 'navbar.troubleshoot'])
    const toggle = wrapper.get('.navbar-toggler')
    const nav = wrapper.get('#navbarSupportedContent')
    await toggle.trigger('click')
    await vi.waitFor(() => expect(nav.classes()).toContain('show'))
    expect(toggle.attributes('aria-expanded')).toBe('true')
    const account = wrapper.get('#navbarUserMenu')
    const theme = wrapper.get('#bd-theme')
    await account.trigger('click')
    expect(account.attributes('aria-expanded')).toBe('true')
    await theme.trigger('click')
    expect(account.attributes('aria-expanded')).toBe('false')
    expect(theme.attributes('aria-expanded')).toBe('true')
    await theme.trigger('click')
    await toggle.trigger('click')
    await vi.waitFor(() => expect(nav.classes()).toContain('collapse'))
    expect(nav.classes()).not.toContain('show')
    expect(toggle.attributes('aria-expanded')).toBe('false')
    const themes = wrapper.findAll('.theme-menu-group button')
    expect(themes.map(button => button.attributes('data-bs-theme-value'))).toEqual([
      'dark', 'dracula', 'mocha', 'ember', 'rose-pine', 'moonlight', 'slate', 'midnight', 'nord',
      'light', 'alucard', 'latte', 'ember-light', 'rose-pine-dawn', 'sunshine', 'indigo', 'ocean',
      'forest', 'rose', 'lavender', 'monochrome',
    ])
    expect(wrapper.get('.theme-menu-group .active').text()).toBe('navbar.theme_rose_pine')
    for (const button of themes) {
      const id = button.attributes('data-bs-theme-value')
      expect(button.text()).toBe('navbar.theme_' + id.replaceAll('-', '_'))
      await button.trigger('click')
      expect(localStorage.getItem('theme')).toBe(id)
      expect(button.attributes('aria-pressed')).toBe('true')
      expect(wrapper.get('.theme-icon-active svg').html()).toBe(button.get('svg').html())
    }
  } finally {
    wrapper.unmount()
    localStorage.removeItem('theme')
    delete document.documentElement.dataset.theme
    delete document.documentElement.dataset.bsTheme
    vi.unstubAllGlobals()
  }
})

describe('initApp', () => {
  it('waits for the locale before installing and mounting the application', async () => {
    const app = appContext()
    const locale = { global: {} }
    const initialization = Promise.withResolvers()
    createI18n.mockReturnValue(initialization.promise)

    initApp(app)
    expect(app.mount).not.toHaveBeenCalled()

    initialization.resolve(locale)
    await flushPromises()

    expect(app.use).toHaveBeenCalledExactlyOnceWith(locale)
    expect(app.provide).toHaveBeenCalledExactlyOnceWith('i18n', locale.global)
    expect(app.mount).toHaveBeenCalledExactlyOnceWith('#app')
    expect(app.use.mock.invocationCallOrder[0]).toBeLessThan(app.provide.mock.invocationCallOrder[0])
    expect(app.provide.mock.invocationCallOrder[0]).toBeLessThan(app.mount.mock.invocationCallOrder[0])
    expect(console.error).not.toHaveBeenCalled()
  })

  it('runs the optional configuration callback after mounting', async () => {
    const app = appContext()
    const config = vi.fn()
    createI18n.mockResolvedValue({ global: {} })

    initApp(app, config)
    await flushPromises()

    expect(config).toHaveBeenCalledExactlyOnceWith(app)
    expect(app.mount.mock.invocationCallOrder[0]).toBeLessThan(config.mock.invocationCallOrder[0])
    expect(console.error).not.toHaveBeenCalled()
  })

  it('reports locale initialization rejection without mounting', async () => {
    const app = appContext()
    const config = vi.fn()
    const error = new Error('Locale unavailable')
    createI18n.mockRejectedValue(error)

    initApp(app, config)
    await flushPromises()

    expect(console.error).toHaveBeenCalledExactlyOnceWith('Failed to initialize Sunbeam', error)
    expect(app.use).not.toHaveBeenCalled()
    expect(app.provide).not.toHaveBeenCalled()
    expect(app.mount).not.toHaveBeenCalled()
    expect(config).not.toHaveBeenCalled()
  })

  it('reports exceptions from the configuration callback', async () => {
    const app = appContext()
    const error = new Error('Configuration failed')
    const config = vi.fn(() => { throw error })
    createI18n.mockResolvedValue({ global: {} })

    initApp(app, config)
    await flushPromises()

    expect(app.mount).toHaveBeenCalledExactlyOnceWith('#app')
    expect(config).toHaveBeenCalledExactlyOnceWith(app)
    expect(console.error).toHaveBeenCalledExactlyOnceWith('Failed to initialize Sunbeam', error)
  })
})
