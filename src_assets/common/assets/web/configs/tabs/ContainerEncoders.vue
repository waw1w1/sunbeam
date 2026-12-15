<script>
import NvidiaNvencEncoder from './encoders/NvidiaNvencEncoder.vue'
import IntelQuickSyncEncoder from './encoders/IntelQuickSyncEncoder.vue'
import AmdAmfEncoder from './encoders/AmdAmfEncoder.vue'
import VideotoolboxEncoder from './encoders/VideotoolboxEncoder.vue'
import SoftwareEncoder from './encoders/SoftwareEncoder.vue'
import VAAPIEncoder from './encoders/VAAPIEncoder.vue'
import VulkanEncoder from './encoders/VulkanEncoder.vue'

/** @brief Use a single set of encoder identifiers for navigation and tab selection. */
export const encoders = {
  nv: NvidiaNvencEncoder,
  qsv: IntelQuickSyncEncoder,
  amd: AmdAmfEncoder,
  vt: VideotoolboxEncoder,
  vaapi: VAAPIEncoder,
  vulkan: VulkanEncoder,
  sw: SoftwareEncoder,
}
</script>

<script setup>
import { ref } from 'vue'

const props = defineProps({
  platform: String,
  config: Object,
  currentTab: String,
})

const config = ref(props.config)
</script>

<template>
  <component v-if="encoders[currentTab]" :is="encoders[currentTab]" :platform="platform" :config="config" />
</template>
