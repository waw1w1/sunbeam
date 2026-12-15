<script setup>
/** @brief Keep select values as strings and use the option's configuration key unless a shared label is specified. */
const model = defineModel({ required: true })
defineProps({
  id: { type: String, required: true },
  values: { type: Array, required: true },
  labels: Object,
  hideDescription: Boolean,
})
</script>

<template>
  <div class="mb-3">
    <label :for="id" class="form-label">{{ $t('config.' + id) }}</label>
    <select :id="id" class="form-select" v-model="model">
      <option v-for="value in values" :key="value" :value="value">
        {{ $t(labels?.[value] ?? 'config.' + id + '_' + value) }}
      </option>
    </select>
    <div v-if="!hideDescription" class="form-text">{{ $t('config.' + id + '_desc') }}</div>
  </div>
</template>
