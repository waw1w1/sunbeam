<script setup>
import ConfigSelect from '../../ConfigSelect.vue'
import EncoderGroup from './EncoderGroup.vue'
import { ref } from 'vue'
import Checkbox from '../../../Checkbox.vue'

const props = defineProps({ platform: String, config: Object })
const config = ref(props.config)
</script>

<template>
  <div id="amd-amf-encoder" class="config-page">
    <!-- AMF Usage -->
    <ConfigSelect id="amd_usage" v-model="config.amd_usage"
                  :values="['transcoding', 'webcam', 'lowlatency_high_quality', 'lowlatency', 'ultralowlatency']" />

    <!-- AMD Rate Control group options -->
    <EncoderGroup panel="One" :title="$t('config.amd_rc_group')">
      <!-- AMF Rate Control -->
      <ConfigSelect id="amd_rc" v-model="config.amd_rc"
                    :values="['cbr', 'cqp', 'vbr_latency', 'vbr_peak']" />

      <!-- AMF HRD Enforcement -->
      <Checkbox class="mb-3" id="amd_enforce_hrd" locale-prefix="config"
                v-model="config.amd_enforce_hrd" default="false" />

      <!-- AMF Max AU Size -->
      <div class="mb-3">
        <label for="amd_max_au_size" class="form-label">{{ $t('config.amd_max_au_size') }}</label>
        <input type="number" class="form-control" id="amd_max_au_size"
               placeholder="-1" min="-1" max="2147483647" v-model="config.amd_max_au_size" />
        <div class="form-text">{{ $t('config.amd_max_au_size_desc') }}</div>
      </div>
    </EncoderGroup>

    <!-- AMF Quality group options -->
    <EncoderGroup panel="Two" :title="$t('config.amd_quality_group')">
      <!-- AMF Quality -->
      <ConfigSelect id="amd_quality" v-model="config.amd_quality"
                    :values="['speed', 'balanced', 'quality']" />

      <!-- AMD Preanalysis -->
      <Checkbox class="mb-3" id="amd_preanalysis" locale-prefix="config"
                v-model="config.amd_preanalysis" default="false" />

      <!-- AMD VBAQ -->
      <Checkbox class="mb-3" id="amd_vbaq" locale-prefix="config"
                v-model="config.amd_vbaq" default="true" />

      <!-- AMF Coder (H264) -->
      <ConfigSelect id="amd_coder" v-model="config.amd_coder" :values="['auto', 'cabac', 'cavlc']"
                    :labels="{ 'auto': 'config.ffmpeg_auto', 'cabac': 'config.coder_cabac', 'cavlc': 'config.coder_cavlc' }" />
    </EncoderGroup>
  </div>
</template>
