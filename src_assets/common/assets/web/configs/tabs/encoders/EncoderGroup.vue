<script setup>
/** @brief Keep the same collapse targets across encoder tabs, which mount one at a time. */
defineProps({
  panel: { type: String, required: true },
  title: { type: String, required: true },
})
</script>

<template>
  <div class="mb-3 accordion">
    <div class="accordion-item">
      <h2 class="accordion-header">
        <button class="accordion-button" type="button" data-bs-toggle="collapse"
                :data-bs-target="'#panelsStayOpen-collapse' + panel">
          {{ title }}
        </button>
      </h2>
      <div :id="'panelsStayOpen-collapse' + panel" class="accordion-collapse collapse show"
           :aria-labelledby="'panelsStayOpen-heading' + panel">
        <div class="accordion-body">
          <slot />
        </div>
      </div>
    </div>
  </div>
</template>
