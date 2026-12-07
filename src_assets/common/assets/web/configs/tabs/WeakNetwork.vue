<script setup>
import Checkbox from '../../Checkbox.vue'
import { ref } from 'vue'

/** @brief Both switches edit the shared settings model without changing the saved manual FEC. */
const props = defineProps({ config: { type: Object, required: true } })
const config = ref(props.config)
</script>

<template>
  <div id="weak_network" class="config-page">
    <Checkbox class="mb-3 form-switch" id="auto_fec" locale-prefix="config"
              v-model="config.auto_fec" />
    <Checkbox class="mb-3 form-switch" id="packet_pacing" locale-prefix="config"
              v-model="config.packet_pacing" />
  </div>
</template>
