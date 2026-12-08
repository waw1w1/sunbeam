import { flushPromises, mount } from '@vue/test-utils'
import { createI18n } from 'vue-i18n'
import zh from '../../src_assets/common/assets/web/public/assets/locale/zh.json'
import en from '../../src_assets/common/assets/web/public/assets/locale/en.json'
import { afterEach, expect, it, vi } from 'vitest'
import Ddns from '../../src_assets/common/assets/web/configs/tabs/Ddns.vue'
import tabs from '../../src_assets/common/assets/web/configs/config_tabs.json'
import { apiFetch } from '../../src_assets/common/assets/web/fetch_utils'

vi.mock('../../src_assets/common/assets/web/fetch_utils', () => ({ apiFetch: vi.fn() }))

const initial = () => ({
  events: [], installed: true, enabled: false, running: false, interfaces: ['Ethernet'],
  providers: { alidns: ['Aliyun', 'ID', 'Secret'], cloudflare: ['Cloudflare', '', 'Token'] },
  sources: { ipv4: ['https://4.ipw.cn'], ipv6: ['https://6.ipw.cn'] },
  config: { enabled: false, interval: 300, cache: 5, resolver: '', dnsconf: [] },
})

let wrapper
afterEach(() => {
  wrapper?.unmount()
  vi.resetAllMocks()
  vi.useRealTimers()
})

/** @brief Mount the isolated form with the same API boundary used by the host. */
async function open() {
  apiFetch.mockResolvedValue({ ok: true, json: initial })
  wrapper = mount(Ddns, { global: { mocks: { $t: key => key } } })
  await flushPromises()
}

it('places DDNS after weak network without contributing fields to the main configuration', () => {
  expect(tabs[tabs.findIndex(tab => tab.id === 'weak_network') + 1]).toMatchObject({ id: 'ddns', options: {} })
})

it('renders Chinese labels including provider-specific fields without English fallback', async () => {
  for (const key of Object.keys(en.config.ddns)) expect(zh.config.ddns[key]).toBeTruthy()
  const data = initial()
  data.providers.alidns = ['Aliyun', 'AccessKey ID', 'AccessKey Secret']
  apiFetch.mockResolvedValue({ ok: true, json: () => data })
  const i18n = createI18n({ locale: 'zh', messages: { zh } })
  wrapper = mount(Ddns, { global: { plugins: [i18n] } })
  await flushPromises()
  await wrapper.get('#ddns-enable').setValue(true)
  expect(wrapper.text()).toContain('阿里云 DNS')
  expect(wrapper.text()).toContain('访问密钥 ID（AccessKey ID）')
  expect(wrapper.text()).toContain('保存并应用 DDNS 设置')
})

it('allows event updates only when all enabled addresses use network adapters', async () => {
  await open()
  await wrapper.get('#ddns-enable').setValue(true)
  const toggle = wrapper.get('#ddns-on-change')
  expect(toggle.element.disabled).toBe(true)
  await wrapper.get('#ipv40').setValue(false)
  await wrapper.get('#ipv60').setValue(true)
  await wrapper.findAll('select')[1].setValue('netInterface')
  expect(toggle.element.disabled).toBe(false)
  await toggle.setValue(true)
  expect(wrapper.findAll('input[type=number]')).toHaveLength(1)
  await wrapper.get('form').trigger('submit')
  expect(JSON.parse(apiFetch.mock.calls[1][1].body).on_change).toBe(true)
})

it('shows a successful idle worker as listening and identifies failures separately', async () => {
  const data = { ...initial(), enabled: true, on_change: true, onceInstalled: true, outcome: 'unchanged' }
  apiFetch.mockResolvedValue({ ok: true, json: () => data })
  wrapper = mount(Ddns, { global: { mocks: { $t: key => key } } })
  await flushPromises()
  expect(wrapper.text()).toContain('config.ddns.watching')
  expect(wrapper.text()).toContain('config.ddns.unchanged')
  apiFetch.mockResolvedValueOnce({ ok: true, json: () => ({ ...data, retrying: true, outcome: 'noAddress' }) })
  await wrapper.findAll('section button')[0].trigger('click')
  await flushPromises()
  expect(wrapper.text()).toContain('config.ddns.retryScheduled')
  expect(wrapper.text()).toContain('config.ddns.noAddress')
})

it('sends separate record lists and clears old credentials when changing providers', async () => {
  await open()
  await wrapper.get('#ddns-enable').setValue(true)
  await wrapper.findAll('input[type=password]')[1].setValue('old-secret')
  await wrapper.get('select').setValue('cloudflare')
  expect(wrapper.findAll('input[type=password]')).toHaveLength(1)
  expect(wrapper.get('input[type=password]').element.value).toBe('')
  await wrapper.get('input[type=password]').setValue('new-token')
  await wrapper.get('textarea').setValue('a.example.org\nb.example.org')
  await wrapper.get('#ipv60').setValue(true)
  await wrapper.findAll('textarea')[1].setValue('c.example.org')
  await wrapper.get('form').trigger('submit')
  await flushPromises()
  const [url, options] = apiFetch.mock.calls[1]
  expect(url).toBe('./api/ddns/config')
  expect(options.method).toBe('POST')
  const group = JSON.parse(options.body).dnsconf[0]
  expect(group.dns).toMatchObject({ name: 'cloudflare', secret: 'new-token' })
  expect(group.ipv4.domains).toEqual(['a.example.org', 'b.example.org'])
  expect(group.ipv6.domains).toEqual(['c.example.org'])
  expect(wrapper.text()).toContain('config.ddns.saved')
})

it('polls for asynchronous DNS answers without overwriting the form', async () => {
  vi.useFakeTimers({ toFake: ['setInterval', 'clearInterval'] })
  await open()
  await wrapper.get('#ddns-enable').setValue(true)
  apiFetch.mockResolvedValueOnce({ ok: true, json: () => ({ ...initial(), checking: true }) })
  await wrapper.findAll('section button')[1].trigger('click')
  await flushPromises()
  expect(apiFetch.mock.calls[1][0]).toBe('./api/ddns/check')
  expect(apiFetch.mock.calls[1][1].method).toBe('POST')
  apiFetch.mockResolvedValueOnce({ ok: true, json: () => ({
    ...initial(), checking: false, records: [{ host: 'a.example.org', family: 'ipv4', values: ['192.0.2.1'] }],
  }) })
  await vi.advanceTimersByTimeAsync(5000)
  await flushPromises()
  expect(wrapper.text()).toContain('192.0.2.1')
  expect(wrapper.get('#ddns-enable').element.checked).toBe(true)
})

it('keeps edits and does not display a rejected request body', async () => {
  await open()
  await wrapper.get('#ddns-enable').setValue(true)
  apiFetch.mockResolvedValueOnce({ ok: false, json: () => ({ error: 'secret' }) })
  await wrapper.get('form').trigger('submit')
  await flushPromises()
  expect(wrapper.get('[role=status]').text()).toBe('config.ddns.error')
  expect(wrapper.get('#ddns-enable').element.checked).toBe(true)
})
