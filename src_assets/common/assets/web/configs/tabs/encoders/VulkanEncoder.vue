<script setup>
import ConfigSelect from '../../ConfigSelect.vue'
import { ref } from 'vue'

const props = defineProps({ platform: String, config: Object })
const config = ref(props.config)
</script>

<template>
  <div id="vulkan-encoder" class="config-page">
    <!-- Tuning -->
    <ConfigSelect id="vk_tune" v-model="config.vk_tune" :values="['0', '1', '2', '3']"
                  :labels="{ '0': '_common.auto', '1': 'config.vk_tune_hq', '2': 'config.vk_tune_ll', '3': 'config.vk_tune_ull' }" />

    <!-- Rate Control -->
    <ConfigSelect id="vk_rc_mode" v-model="config.vk_rc_mode" :values="['0', '1', '2', '4']"
                  :labels="{ '0': '_common.auto', '1': 'config.vk_rc_cqp', '2': 'config.vk_rc_cbr', '4': 'config.vk_rc_vbr' }" />

    <!-- Quality -->
    <ConfigSelect id="vk_quality" v-model="config.vk_quality" :values="['speed', 'balanced', 'quality']" />
  </div>
</template>
