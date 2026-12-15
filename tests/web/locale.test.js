import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'

vi.mock('vue-i18n', () => ({
  createI18n: vi.fn(options => options),
}))

import { createI18n } from 'vue-i18n'
import createSunshineI18n, { loadLocaleMessages } from '../../src_assets/common/assets/web/locale.js'

describe('locale initialization', () => {
  it('brands translated text and the English fallback without changing message keys', async () => {
    const { messages } = await loadLocaleMessages('zh', async () => ({
      config: { sunshine_name: 'Sunshine 与 Moonlight {name}' },
    }))
    expect(messages.zh.config.sunshine_name).toBe('Sunbeam 与 Moonbeam {name}')
    expect(messages.en.index.description).toContain('Sunbeam')
    expect(messages.en.index.description).toContain('Moonbeam')
    expect(messages.en.config.packetsize_desc).toContain('Moonlight for Android/iOS')
  })

  it('loads the weak network settings in every bundled locale without fallback', async () => {
    const files = import.meta.glob('../../src_assets/common/assets/web/public/assets/locale/*.json')
    expect(Object.keys(files).length).toBeGreaterThan(1)
    for (const [path, load] of Object.entries(files)) {
      const locale = path.split('/').pop().replace('.json', '')
      const loadCatalog = vi.fn(async () => (await load()).default)
      const { messages } = await loadLocaleMessages(locale, loadCatalog)
      if (locale === 'en') {
        expect(loadCatalog).not.toHaveBeenCalled()
      } else {
        expect(loadCatalog).toHaveBeenCalledWith('./assets/locale/' + locale + '.json')
      }
      for (const key of ['category_weak_network', 'auto_fec', 'auto_fec_desc', 'packet_pacing', 'packet_pacing_desc']) {
        expect(messages[locale].config[key], `${locale}.${key}`).toMatch(/\S/)
      }
    }
  })

  afterEach(() => {
    vi.unstubAllGlobals()
    vi.restoreAllMocks()
  })

  beforeEach(() => {
    createI18n.mockClear()
    document.documentElement.removeAttribute('lang')
  })

  it('loads a bundled configured locale', async () => {
    vi.stubGlobal('fetch', vi.fn()
      .mockResolvedValueOnce({ json: async () => ({ locale: 'de' }) })
      .mockResolvedValueOnce({ json: async () => ({ greeting: 'Hallo' }) }))

    const i18n = await createSunshineI18n()

    expect(fetch).toHaveBeenCalledWith('./api/configLocale')
    expect(fetch).toHaveBeenCalledWith('./assets/locale/de.json')
    expect(document.documentElement.lang).toBe('de')
    expect(i18n.locale).toBe('de')
    expect(i18n.fallbackLocale).toBe('en')
    expect(i18n.messages.en).toBeDefined()
    expect(i18n.messages.de).toEqual({ greeting: 'Hallo' })
  })

  it.each([
    ['an unsupported locale', 'unsupported'],
    ['a prototype property', '__proto__'],
    ['a non-string value', null],
  ])('falls back to English for %s', async (_description, locale) => {
    vi.stubGlobal('fetch', vi.fn(async () => ({
      json: async () => ({ locale }),
    })))

    const i18n = await createSunshineI18n()

    expect(document.documentElement.lang).toBe('en')
    expect(i18n.locale).toBe('en')
    expect(Object.keys(i18n.messages)).toEqual(['en'])
  })

  it('falls back to English when a bundled translation fails to load', async () => {
    const error = vi.spyOn(console, 'error').mockImplementation(() => {})
    const loadTranslation = async () => {
      throw new Error('translation unavailable')
    }

    const result = await loadLocaleMessages('de', loadTranslation)

    expect(result.locale).toBe('en')
    expect(Object.keys(result.messages)).toEqual(['en'])
    expect(error).toHaveBeenCalledWith('Failed to download translations', expect.any(Error))
    error.mockRestore()
  })

  it('omits malformed messages while preserving valid translations and interpolation syntax', async () => {
    const error = vi.spyOn(console, 'error').mockImplementation(() => {})
    const catalog = {
      broken: 'Loadingchar@@0',
      nested: {
        broken: 'Hello {name',
        greeting: 'Hallo {name}',
        list: '{0}',
        literal: "{'@'}",
        linked: '@:nested.greeting',
        plural: 'none | one | {count} items',
        empty: '',
      },
    }
    const original = structuredClone(catalog)

    const result = await loadLocaleMessages('de', async () => catalog)

    expect(result.locale).toBe('de')
    expect(result.messages.de).toEqual({
      nested: {
        greeting: 'Hallo {name}',
        list: '{0}',
        literal: "{'@'}",
        linked: '@:nested.greeting',
        plural: 'none | one | {count} items',
        empty: '',
      },
    })
    expect(result.messages.en).toBeDefined()
    expect(catalog).toEqual(original)
    expect(error).toHaveBeenCalledTimes(2)
    expect(error).toHaveBeenCalledWith('Ignoring invalid translation', 'de', 'broken', expect.any(SyntaxError))
    expect(error).toHaveBeenCalledWith('Ignoring invalid translation', 'de', 'nested.broken', expect.any(SyntaxError))
  })
})
