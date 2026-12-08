import { mount } from '@vue/test-utils'
import { createI18n } from 'vue-i18n'
import { expect, it } from 'vitest'
import ResourceCard from '../../src_assets/common/assets/web/ResourceCard.vue'
import en from '../../src_assets/common/assets/web/public/assets/locale/en.json'

it.each(['zh', 'en'])('credits the upstream project and HID library in %s', locale => {
  const i18n = createI18n({ legacy: false, locale, messages: { [locale]: en } })
  const wrapper = mount(ResourceCard, { global: { plugins: [i18n] } })
  const about = wrapper.get('section')
  expect(about.text()).toContain(locale === 'zh' ? '独立维护' : 'independently maintained')
  expect(about.text()).toContain(locale === 'zh' ? '内置 ddns-go' : 'Built-in ddns-go')
  expect(about.text()).toContain('Copyright (c) 2020 jeessy')
  expect(about.get('a[href="/config#ddns"]').text()).toContain('DDNS Go')
  expect(about.get('a[href="https://github.com/jeessy2/ddns-go"]').text()).toBe('ddns-go')
  expect(about.get('p.small a[href="/assets/NOTICE.txt"]').text()).toContain('MIT')
  expect(about.text()).toContain('Copyright (c) 2026 Chase Payne')
  expect(about.text()).toContain('Nonary/libvirtualgamepad v0.1.0-beta.10')
  expect(about.text()).toContain('Vibeshine 2.18.9')
  expect(about.get('a[href="https://github.com/SunshineStream/Sunshine"]').text()).toBe('Sunshine')
  for (const name of ['LICENSE', 'NOTICE', 'ThirdParty-VHF']) {
    expect(about.find('a[href="/assets/' + name + '.txt"]').exists()).toBe(true)
  }
})
