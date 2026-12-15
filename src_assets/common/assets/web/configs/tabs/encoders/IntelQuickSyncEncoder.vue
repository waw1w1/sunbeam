<script setup>
import ConfigSelect from '../../ConfigSelect.vue'
import { ref } from 'vue'
import Checkbox from '../../../Checkbox.vue'

const props = defineProps({ platform: String, config: Object })
const config = ref(props.config)
</script>

<template>
  <div id="intel-quicksync-encoder" class="config-page">
    <!-- QuickSync Preset -->
    <ConfigSelect id="qsv_preset" v-model="config.qsv_preset" hide-description
                  :values="['veryfast', 'faster', 'fast', 'medium', 'slow', 'slower', 'slowest']" />

    <!-- QuickSync Coder (H264) -->
    <ConfigSelect id="qsv_coder" v-model="config.qsv_coder" hide-description
                  :values="['auto', 'cabac', 'cavlc']"
                  :labels="{ 'auto': 'config.ffmpeg_auto', 'cabac': 'config.coder_cabac', 'cavlc': 'config.coder_cavlc' }" />

    <!-- Allow Slow HEVC Encoding -->
    <Checkbox class="mb-3" id="qsv_slow_hevc" locale-prefix="config"
              v-model="config.qsv_slow_hevc" default="false" />
  </div>
</template>
