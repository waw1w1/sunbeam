<script setup>
import ConfigSelect from '../../ConfigSelect.vue'
import { ref } from 'vue'

const props = defineProps({ platform: String, config: Object })
const config = ref(props.config)
</script>

<template>
  <div id="software-encoder" class="config-page">
    <ConfigSelect id="sw_preset" v-model="config.sw_preset"
                  :values="['ultrafast', 'superfast', 'veryfast', 'faster', 'fast', 'medium', 'slow', 'slower', 'veryslow']" />

    <ConfigSelect id="sw_tune" v-model="config.sw_tune"
                  :values="['film', 'animation', 'grain', 'stillimage', 'fastdecode', 'zerolatency']" />
  </div>
</template>
