<script setup>
import ConfigSelect from '../../ConfigSelect.vue'
import EncoderGroup from './EncoderGroup.vue'
import { ref } from 'vue'
import Checkbox from '../../../Checkbox.vue'

const props = defineProps({ platform: String, config: Object })
const config = ref(props.config)

/** @brief Keep forced splitting with a driver-selected strip count separate from explicit three-way splitting. */
const splitModes = [
  { value: 'disabled', label: '_common.disabled' },
  { value: 'driver_decides', label: 'config.nvenc_split_encode_driver_decides_def' },
  { value: 'enabled', label: 'config.vt_software_forced' },
  { value: 'three', label: 'config.nvenc_split_encode_three' },
]
</script>

<template>
  <div id="nvidia-nvenc-encoder" class="config-page">
    <!-- Performance preset -->
    <div class="mb-3">
      <label for="nvenc_preset" class="form-label">{{ $t('config.nvenc_preset') }}</label>
      <select id="nvenc_preset" class="form-select" v-model="config.nvenc_preset">
        <option value="1">P1 {{ $t('config.nvenc_preset_1') }}</option>
        <option v-for="level in ['2', '3', '4', '5', '6']" :key="level" :value="level">P{{ level }}</option>
        <option value="7">P7 {{ $t('config.nvenc_preset_7') }}</option>
      </select>
      <div class="form-text">{{ $t('config.nvenc_preset_desc') }}</div>
    </div>

    <!-- Split frame encoding -->
    <fieldset v-if="platform === 'windows'" id="nvenc_split_encode" class="mb-3"
              aria-describedby="nvenc_split_encode_desc">
      <legend class="form-label float-none fs-6">{{ $t('config.nvenc_split_encode') }}</legend>
      <div class="d-flex flex-wrap gap-2">
        <div v-for="mode in splitModes" :key="mode.value" class="form-check form-check-inline mb-0">
          <input type="radio" class="form-check-input" name="nvenc_split_encode"
                 :id="'nvenc_split_encode_' + mode.value" :value="mode.value" v-model="config.nvenc_split_encode">
          <label class="form-check-label" :for="'nvenc_split_encode_' + mode.value">
            {{ $t(mode.label) }}<template v-if="mode.value === 'enabled'"> ({{ $t('_common.enabled') }})</template>
          </label>
        </div>
      </div>
      <div id="nvenc_split_encode_desc" class="form-text">{{ $t('config.nvenc_split_encode_desc') }}</div>
    </fieldset>

    <!-- Two-pass mode -->
    <ConfigSelect id="nvenc_twopass" v-model="config.nvenc_twopass"
                  :values="['disabled', 'quarter_res', 'full_res']" />

    <Checkbox v-if="platform === 'windows'" class="mb-3" id="nvenc_static_saver" locale-prefix="config"
              v-model="config.nvenc_static_saver" default="false" />

    <Checkbox v-if="platform === 'windows'" class="mb-3" id="nvenc_local_updates" locale-prefix="config"
              v-model="config.nvenc_local_updates" default="false" />

    <!-- Spatial AQ -->
    <Checkbox class="mb-3" id="nvenc_spatial_aq" locale-prefix="config"
              v-model="config.nvenc_spatial_aq" default="false" />

    <!-- Single-frame VBV/HRD percentage increase -->
    <div class="mb-3">
      <label for="nvenc_vbv_increase" class="form-label">{{ $t('config.nvenc_vbv_increase') }}</label>
      <input type="number" min="0" max="400" class="form-control" id="nvenc_vbv_increase" placeholder="0"
             v-model="config.nvenc_vbv_increase" />
      <div class="form-text">
        {{ $t('config.nvenc_vbv_increase_desc') }}<br>
        <br>
        <a href="https://en.wikipedia.org/wiki/Video_buffering_verifier">VBV/HRD</a>
      </div>
    </div>

    <!-- Miscellaneous options -->
    <EncoderGroup panel="One" :title="$t('config.misc')">
      <!-- NVENC Realtime HAGS priority -->
      <Checkbox v-if="platform === 'windows'" class="mb-3" id="nvenc_realtime_hags" locale-prefix="config"
                v-model="config.nvenc_realtime_hags" default="true">
        <br>
        <br>
        <a href="https://devblogs.microsoft.com/directx/hardware-accelerated-gpu-scheduling/">HAGS</a>
      </Checkbox>

      <!-- Prefer lower encoding latency over power savings -->
      <Checkbox v-if="platform === 'windows'" class="mb-3" id="nvenc_latency_over_power" locale-prefix="config"
                v-model="config.nvenc_latency_over_power" default="true" />

      <!-- Present OpenGL/Vulkan on top of DXGI -->
      <Checkbox v-if="platform === 'windows'" class="mb-3" id="nvenc_opengl_vulkan_on_dxgi" locale-prefix="config"
                v-model="config.nvenc_opengl_vulkan_on_dxgi" default="true" />

      <!-- NVENC H264 CAVLC -->
      <Checkbox class="mb-3" id="nvenc_h264_cavlc" locale-prefix="config"
                v-model="config.nvenc_h264_cavlc" default="false" />
    </EncoderGroup>
  </div>
</template>
