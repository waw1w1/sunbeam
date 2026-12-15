<script setup>
import ConfigSelect from '../../ConfigSelect.vue'
import { ref } from 'vue'
import Checkbox from '../../../Checkbox.vue'

const props = defineProps({ platform: String, config: Object })
const config = ref(props.config)
</script>

<template>
  <div id="videotoolbox-encoder" class="config-page">
    <!-- Presets -->
    <ConfigSelect id="vt_coder" v-model="config.vt_coder" hide-description
                  :values="['auto', 'cabac', 'cavlc']"
                  :labels="{ 'auto': '_common.auto', 'cabac': 'config.coder_cabac', 'cavlc': 'config.coder_cavlc' }" />
    <Checkbox class="mb-3" id="vt_realtime" locale-prefix="config"
              v-model="config.vt_realtime" default="true" desc="" />
  </div>
</template>
