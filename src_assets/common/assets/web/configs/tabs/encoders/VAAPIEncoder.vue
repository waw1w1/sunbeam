<script setup>
import ConfigSelect from '../../ConfigSelect.vue'
import EncoderGroup from './EncoderGroup.vue'
import { ref } from 'vue'
import Checkbox from '../../../Checkbox.vue'

const props = defineProps({ platform: String, config: Object })
const config = ref(props.config)
</script>

<template>
  <div id="vaapi-encoder" class="config-page">
    <!-- VAAPI Rate Control group options -->
    <EncoderGroup panel="One" :title="$t('config.vaapi_rc_group')">
      <!-- VAAPI Rate Control -->
      <ConfigSelect id="vaapi_rc" v-model="config.vaapi_rc"
                    :values="['auto', 'avbr', 'vbr', 'cbr', 'cqp', 'icq', 'qvbr']"
                    :labels="{ 'auto': 'auto' }" />

      <!-- BLBRC -->
      <Checkbox class="mb-3" id="vaapi_blbrc" locale-prefix="config"
                v-model="config.vaapi_blbrc" default="false" />

      <!-- Strict RC Buffer -->
      <Checkbox class="mb-3" id="vaapi_strict_rc_buffer" locale-prefix="config"
                v-model="config.vaapi_strict_rc_buffer" default="false" />
    </EncoderGroup>

    <!-- VAAPI Quality group options -->
    <EncoderGroup panel="Two" :title="$t('config.vaapi_quality_group')">
      <!-- VAAPI Quality -->
      <ConfigSelect id="vaapi_quality" v-model="config.vaapi_quality"
                    :values="['auto', 'speed', 'balanced', 'quality']"
                    :labels="{ 'auto': 'auto' }" />
    </EncoderGroup>
  </div>
</template>
