<script setup>
defineProps({
  platform: {
    type: String,
    required: true
  }
})
</script>

<template>
  <slot v-if="platform === 'windows' || platform === 'macos'" :name="platform" />
  <slot v-else-if="platform === 'freebsd' || platform === 'linux'"
        :name="$slots[platform] ? platform : 'linuxFreebsd'" />
</template>
