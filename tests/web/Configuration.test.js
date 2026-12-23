import { flushPromises, mount } from '@vue/test-utils'
import { describe, expect, it, vi } from 'vitest'

import Config from '../../src_assets/common/assets/web/Config.vue'
import configTabs from '../../src_assets/common/assets/web/configs/config_tabs.json'
import DisplayDeviceOptions from '../../src_assets/common/assets/web/configs/tabs/audiovideo/DisplayDeviceOptions.vue'
import Advanced from '../../src_assets/common/assets/web/configs/tabs/Advanced.vue'
import General from '../../src_assets/common/assets/web/configs/tabs/General.vue'
import Inputs from '../../src_assets/common/assets/web/configs/tabs/Inputs.vue'
import Network from '../../src_assets/common/assets/web/configs/tabs/Network.vue'
import WeakNetwork from '../../src_assets/common/assets/web/configs/tabs/WeakNetwork.vue'
import PlatformLayout from '../../src_assets/common/assets/web/PlatformLayout.vue'
import ContainerEncoders from '../../src_assets/common/assets/web/configs/tabs/ContainerEncoders.vue'
import NvidiaNvencEncoder from '../../src_assets/common/assets/web/configs/tabs/encoders/NvidiaNvencEncoder.vue'

const globalOptions = {
  mocks: {
    $t: key => key,
  },
  stubs: {
    Checkbox: true,
    Info: true,
    PlatformLayout: {
      template: '<div><slot name="windows" /></div>',
    },
    Play: true,
    Plus: true,
    Shield: true,
    Trash2: true,
    TriangleAlert: true,
    Undo: true,
  },
}

describe('configuration sidebar', () => {
  it.each([
    ['windows', ['ddns', 'nv', 'qsv', 'amd', 'sw']],
    ['linux', ['nv', 'vaapi', 'vulkan', 'sw']],
    ['freebsd', ['nv', 'vaapi', 'vulkan', 'sw']],
    ['macos', ['vt', 'sw']],
  ])('switches every %s tab without leaving the current URL', async (platform, specific) => {
    const ids = ['general', 'input', 'av', 'network', 'files', 'advanced', 'weak_network', ...specific]
    const request = vi.spyOn(globalThis, 'fetch').mockResolvedValue({ json: async () => ({ platform }) })
    const initial = window.location.href
    const wrapper = mount(Config, {
      shallow: true,
      global: { mocks: globalOptions.mocks },
    })
    try {
      await flushPromises()
      const groups = wrapper.findAll('.config-nav .config-nav-list')
      expect(groups).toHaveLength(2)
      expect(groups[1].findAll('button')).toHaveLength(specific.filter(id => id !== 'ddns').length)
      const buttons = wrapper.findAll('.config-nav .nav-link')
      expect(buttons.map(button => button.text())).toEqual(ids.map(id => configTabs.find(tab => tab.id === id).nameKey))
      for (const [index, button] of buttons.entries()) {
        expect(button.element.tagName).toBe('BUTTON')
        expect(button.attributes('type')).toBe('button')
        await button.trigger('click')
        expect(wrapper.vm.currentTab).toBe(ids[index])
        expect(wrapper.findAll('.config-nav .nav-link.active')).toHaveLength(1)
        expect(button.classes()).toContain('active')
        expect(window.location.href).toBe(initial)
      }
    } finally {
      wrapper.unmount()
      request.mockRestore()
    }
  })
})

describe('shared encoder and network settings', () => {
  it.each([
    ['nv', 'nvenc_twopass', 'full_res', 'config.nvenc_twopass_full_res'],
    ['qsv', 'qsv_coder', 'auto', 'config.ffmpeg_auto'],
    ['amd', 'amd_quality', 'speed', 'config.amd_quality_speed'],
    ['vt', 'vt_coder', 'auto', '_common.auto'],
    ['vaapi', 'vaapi_rc', 'auto', 'auto'],
    ['vulkan', 'vk_rc_mode', '4', 'config.vk_rc_vbr'],
    ['sw', 'sw_tune', 'film', 'config.sw_tune_film'],
  ])('mounts the %s panel with its original option labels and string values', async (currentTab, id, value, label) => {
    const defaults = configTabs.find(tab => tab.id === currentTab).options
    const config = { ...defaults }
    const wrapper = mount(ContainerEncoders, { props: { currentTab, config, platform: 'windows' }, global: globalOptions })
    const select = wrapper.get('select#' + id)
    expect(select.element.value).toBe(String(defaults[id]))
    expect(select.get('option[value="' + value + '"]').text()).toBe(label)
    expect(wrapper.get('label[for="' + id + '"]').text()).toBe('config.' + id)
    expect(select.element.nextElementSibling !== null).toBe(!['vt', 'qsv'].includes(currentTab))
    expect(config).toEqual(defaults)

    for (const option of select.findAll('option')) {
      await select.setValue(option.element.value)
      expect(config).toEqual({ ...defaults, [id]: option.element.value })
    }
    await wrapper.setProps({ currentTab: 'network' })
    expect(wrapper.find('select').exists()).toBe(false)
    await wrapper.setProps({ currentTab })
    expect(wrapper.get('select#' + id).element.value).toBe(config[id])
  })

  it('keeps LAN and WAN labels distinct and reacts to a change of web access scope', async () => {
    const config = { ...configTabs.find(tab => tab.id === 'network').options }
    const wrapper = mount(Network, { props: { platform: 'windows', config }, global: globalOptions })
    expect(wrapper.get('#lan_encryption_mode option[value="0"]').text()).toBe('_common.disabled_def')
    expect(wrapper.get('#wan_encryption_mode option[value="0"]').text()).toBe('_common.disabled')
    const scope = wrapper.get('#origin_web_ui_allowed')
    for (const value of ['wan', 'pc', 'lan']) {
      await scope.setValue(value)
      expect(config.origin_web_ui_allowed).toBe(value)
      expect(wrapper.find('.alert-warning').exists()).toBe(value === 'wan')
    }
  })

  it('uses shared Linux and FreeBSD content only when the platform slot is absent', async () => {
    const wrapper = mount(PlatformLayout, {
      props: { platform: 'freebsd' },
      slots: { linuxFreebsd: 'common', linux: 'specific', windows: 'windows' },
    })
    expect(wrapper.text()).toBe('common')
    for (const [platform, text] of [['linux', 'specific'], ['windows', 'windows'], ['macos', ''], ['other', '']]) {
      await wrapper.setProps({ platform })
      expect(wrapper.text()).toBe(text)
    }
  })
})

describe('NVENC split frame encoding', () => {
  const defaults = configTabs.find(tab => tab.id === 'nv').options

  it('restores forced mode and writes only the selected NVENC split mode', async () => {
    const config = { ...defaults, nvenc_split_encode: 'enabled', nvenc_preset: 7 }
    const wrapper = mount(NvidiaNvencEncoder, { props: { platform: 'windows', config }, global: globalOptions })
    const modes = wrapper.findAll('#nvenc_split_encode input[type=radio]')
    expect(modes.map(input => input.element.value)).toEqual(['disabled', 'driver_decides', 'enabled', 'three'])
    expect(modes[2].element.checked).toBe(true)
    for (const mode of modes) {
      expect(wrapper.get(`label[for="${mode.attributes('id')}"]`).text()).toBeTruthy()
      await mode.setValue()
      expect(config).toEqual({ ...defaults, nvenc_split_encode: mode.element.value, nvenc_preset: 7 })
      expect(modes.filter(input => input.element.checked)).toHaveLength(1)
    }
  })

  it('changes only the opt-in static screen setting on Windows', async () => {
    const config = { ...defaults, nvenc_split_encode: 'three', nvenc_twopass: 'full_res' }
    const wrapper = mount(NvidiaNvencEncoder, { props: { platform: 'windows', config }, global: globalOptions })
    expect(config.nvenc_static_saver).toBe('disabled')
    wrapper.getComponent('#nvenc_static_saver').vm.$emit('update:modelValue', 'enabled')
    expect(config.nvenc_static_saver).toBe('enabled')
    expect(config.nvenc_local_updates).toBe('disabled')
    wrapper.getComponent('#nvenc_local_updates').vm.$emit('update:modelValue', 'enabled')
    expect(config.nvenc_local_updates).toBe('enabled')
    expect(config.nvenc_static_saver).toBe('enabled')
    expect(config.nvenc_split_encode).toBe('three')
    expect(config.nvenc_twopass).toBe('full_res')
  })

  it('keeps the Windows-only control hidden on Linux', () => {
    const wrapper = mount(NvidiaNvencEncoder, { props: { platform: 'linux', config: { ...defaults } }, global: globalOptions })
    expect(wrapper.find('#nvenc_split_encode').exists()).toBe(false)
    expect(wrapper.find('#nvenc_static_saver').exists()).toBe(false)
    expect(wrapper.find('#nvenc_local_updates').exists()).toBe(false)
  })
})

describe('configuration accessibility', () => {
  it('counts the owner in the Windows Super Screen limit', async () => {
    const config = { ...configTabs.find(tab => tab.id === 'general').options }
    const wrapper = mount(General, { props: { platform: 'windows', config }, global: globalOptions })
    const input = wrapper.get('#super_screen_max_clients')
    expect(input.element.value).toBe('1')
    await input.setValue('2')
    expect(config.super_screen_max_clients).toBe(2)
    await input.setValue('0')
    expect(config.super_screen_max_clients).toBe(1)
    await wrapper.setProps({ platform: 'linux' })
    expect(wrapper.find('#super_screen_max_clients').exists()).toBe(false)
  })

  it('gives every global prep command input an accessible label', () => {
    const wrapper = mount(General, {
      props: {
        platform: 'windows',
        config: {
          global_prep_cmd: [{ do: 'start', elevated: false, undo: 'stop' }],
          system_tray: true,
        },
      },
      global: globalOptions,
    })

    for (const input of wrapper.findAll('#global_prep_cmd tbody input')) {
      expect(wrapper.get(`label[for="${input.attributes('id')}"]`).classes()).toContain('visually-hidden')
    }
  })

  it('associates labels with manual display settings and remapping inputs', () => {
    const manualWrapper = mount(DisplayDeviceOptions, {
      props: {
        platform: 'windows',
        config: {
          dd_configuration_option: 'ensure_active',
          dd_config_revert_on_disconnect: false,
          dd_hdr_option: 'disabled',
          dd_mode_remapping: {
            mixed: [],
            refresh_rate_only: [],
            resolution_only: [],
          },
          dd_refresh_rate_option: 'manual',
          dd_resolution_option: 'manual',
        },
      },
      global: globalOptions,
    })

    expect(manualWrapper.get('label[for="dd_manual_resolution"]')).toBeDefined()
    expect(manualWrapper.get('label[for="dd_manual_refresh_rate"]')).toBeDefined()

    const remappingWrapper = mount(DisplayDeviceOptions, {
      props: {
        platform: 'windows',
        config: {
          dd_configuration_option: 'ensure_active',
          dd_config_revert_on_disconnect: false,
          dd_hdr_option: 'disabled',
          dd_mode_remapping: {
            mixed: [{
              final_refresh_rate: '',
              final_resolution: '',
              requested_fps: '',
              requested_resolution: '',
            }],
            refresh_rate_only: [],
            resolution_only: [],
          },
          dd_refresh_rate_option: 'auto',
          dd_resolution_option: 'auto',
        },
      },
      global: globalOptions,
    })

    for (const input of remappingWrapper.findAll('tbody input')) {
      expect(remappingWrapper.get(`label[for="${input.attributes('id')}"]`).classes()).toContain('visually-hidden')
    }
  })
})

describe('network configuration', () => {
  it('uses the default Moonlight port when the configured port is absent', () => {
    const wrapper = mount(Network, {
      props: {
        platform: 'linux',
        config: { upnp: false, dscp_tagging: 'enabled' },
      },
      global: globalOptions,
    })

    const tableText = wrapper.get('table').text()
    expect(tableText).toContain('47984')
    expect(tableText).toContain('47989')
    expect(tableText).toContain('48010')
    expect(tableText).not.toContain('NaN')
  })

  it('toggles DSCP tagging between enabled and disabled', async () => {
    const config = { upnp: false, dscp_tagging: 'enabled' }
    const wrapper = mount(Network, {
      props: { platform: 'linux', config },
      global: { ...globalOptions, stubs: { ...globalOptions.stubs, Checkbox: false } },
    })
    const input = wrapper.get('#dscp_tagging')

    expect(input.element.checked).toBe(true)

    await input.setValue(false)
    expect(config.dscp_tagging).toBe('disabled')

    await input.setValue(true)
    expect(config.dscp_tagging).toBe('enabled')
  })
})

describe('FEC configuration', () => {
  it('keeps the saved manual percentage while toggling each network feature independently', async () => {
    const index = configTabs.findIndex(tab => tab.id === 'advanced')
    const tab = configTabs[index + 1]
    expect(tab.id).toBe('weak_network')
    const config = { ...tab.options, fec_percentage: 27 }
    const wrapper = mount(WeakNetwork, { props: { config }, global: { mocks: globalOptions.mocks } })
    const advanced = mount(Advanced, { props: { config }, global: globalOptions })
    const manual = advanced.get('#fec_percentage')
    expect(manual.element.disabled).toBe(false)
    await wrapper.get('#auto_fec').setValue(true)
    expect(manual.element.disabled).toBe(true)
    expect(config.packet_pacing).toBe('enabled')
    await wrapper.get('#packet_pacing').setValue(false)
    expect(config.auto_fec).toBe('enabled')
    await wrapper.get('#auto_fec').setValue(false)
    expect(manual.element.disabled).toBe(false)
    expect(config.packet_pacing).toBe('disabled')
    expect(config.fec_percentage).toBe(27)
  })

  it.each([0, 1, 20, 99, 100])('accepts %i percent and updates the configuration', async percentage => {
    const config = { fec_percentage: 20 }
    const wrapper = mount(Advanced, {
      props: { platform: 'macos', config },
      global: globalOptions,
    })
    const input = wrapper.get('#fec_percentage')

    await input.setValue(String(percentage))

    expect(input.element.checkValidity()).toBe(true)
    expect(config.fec_percentage).toBe(percentage)
  })

  it.each([-1, 101, 255, 0.5])('marks %s percent as invalid', async percentage => {
    const wrapper = mount(Advanced, {
      props: { platform: 'macos', config: { fec_percentage: 20 } },
      global: globalOptions,
    })
    const input = wrapper.get('#fec_percentage')

    await input.setValue(String(percentage))

    expect(input.element.checkValidity()).toBe(false)
  })
})

describe('gamepad input configuration', () => {
  function mountInputs(platform, gamepadDriver = '', gamepad = 'auto', controller = 'enabled') {
    return mount(Inputs, {
      props: {
        platform,
        config: {
          controller,
          gamepad,
          gamepad_driver: gamepadDriver,
          keybindings: '[]',
          motion_as_ds4: 'enabled',
          touchpad_as_ds4: 'enabled',
          ds4_back_as_touchpad_click: 'enabled',
          virtualhid_randomize_mac: 'enabled',
          keyboard: 'disabled',
          mouse: 'disabled',
        },
      },
      global: {
        mocks: { $t: key => key },
        stubs: { Checkbox: true, VirtualKeyCodeSelect: true },
      },
    })
  }

  it.each(['freebsd', 'linux', 'macos', 'windows'])('offers all profiles and automatic detection on %s', platform => {
    const wrapper = mountInputs(platform, platform === 'windows' ? 'virtualhid' : '')

    expect(wrapper.find('#gamepad_driver').exists()).toBe(platform === 'windows' || platform === 'macos')
    expect(wrapper.get('#gamepad').findAll('option').map(option => option.attributes('value'))).toEqual([
      'auto', 'generic', 'x360', 'xone', 'xseries', 'ds4', 'ds5', 'switch',
    ])
    expect(wrapper.find('#motion_as_ds4').exists()).toBe(true)
    expect(wrapper.find('#touchpad_as_ds4').exists()).toBe(true)
  })

  it('shows the existing Enable Gamepad Input control on macOS', () => {
    const enabled = mountInputs('macos')
    expect(enabled.find('#controller').exists()).toBe(true)
    expect(enabled.find('#gamepad').exists()).toBe(true)

    const disabled = mountInputs('macos', '', 'auto', 'disabled')
    expect(disabled.find('#controller').exists()).toBe(true)
    expect(disabled.find('#gamepad_driver').exists()).toBe(true)
    expect(disabled.find('#gamepad').exists()).toBe(false)
    expect(disabled.find('#keyboard').exists()).toBe(true)
    expect(disabled.find('#mouse').exists()).toBe(true)
  })

  it.each(['macos', 'windows'])('offers None to disable gamepads on %s', async platform => {
    const wrapper = mountInputs(platform)

    const backend = wrapper.get('#gamepad_driver')
    expect(backend.findAll('option').map(option => option.attributes('value'))).toContain('none')
    if (platform === 'macos') {
      expect(backend.element.value).toBe('virtualhid')
    }

    await backend.setValue('none')
    expect(wrapper.find('#gamepad').exists()).toBe(false)
    expect(wrapper.find('#motion_as_ds4').exists()).toBe(false)
    expect(wrapper.find('#back_button_timeout').exists()).toBe(false)
    expect(wrapper.find('#keyboard').exists()).toBe(true)
    expect(wrapper.find('#mouse').exists()).toBe(true)
  })

  it('limits Windows ViGEmBus to Xbox 360 and DualShock 4', async () => {
    const wrapper = mountInputs('windows', 'virtualhid', 'xone')

    await wrapper.get('#gamepad_driver').setValue('vigembus')

    expect(wrapper.get('#gamepad').findAll('option').map(option => option.attributes('value'))).toEqual([
      'auto', 'x360', 'ds4',
    ])
    expect(wrapper.get('#gamepad').element.value).toBe('auto')
  })
})
