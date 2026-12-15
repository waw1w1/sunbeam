<script setup>
import { loadAutoTheme, setupThemeToggleListener } from './theme'
import { onMounted } from 'vue'
import {
  CloudMoon,
  CloudRain,
  Coffee,
  Contrast,
  Droplet,
  Flame,
  Flower,
  Flower2,
  Ghost,
  Layers,
  Milk,
  MonitorSmartphone,
  Moon,
  Mountain,
  Shuffle,
  Sparkles,
  Sprout,
  Sun,
  Sunrise,
  Sunset,
  TreePine,
  Trees,
  Waves,
} from '@lucide/vue'

/** @brief Theme IDs and their icons in menu order. */
const themeGroups = {
  dark: {
    dark: Moon,
    dracula: Ghost,
    mocha: Coffee,
    ember: Flame,
    'rose-pine': TreePine,
    moonlight: CloudMoon,
    slate: Layers,
    midnight: CloudRain,
    nord: Mountain,
  },
  light: {
    light: Sun,
    alucard: Droplet,
    latte: Milk,
    'ember-light': Sunset,
    'rose-pine-dawn': Sprout,
    sunshine: Sunrise,
    indigo: Sparkles,
    ocean: Waves,
    forest: Trees,
    rose: Flower,
    lavender: Flower2,
    monochrome: Contrast,
  },
}

onMounted(() => {
  loadAutoTheme()
  setupThemeToggleListener()
})
</script>

<template>
  <div class="dropdown bd-mode-toggle">
    <a class="nav-link dropdown-toggle d-flex align-items-center"
            id="bd-theme"
            type="button"
            aria-expanded="false"
            data-bs-toggle="dropdown"
            aria-label="{{ $t('navbar.toggle_theme') }} ({{ $t('navbar.theme_auto') }})">
      <span class="theme-icon-active">
        <MonitorSmartphone :size="18" class="icon"></MonitorSmartphone>
      </span>
      <span id="bd-theme-text">{{ $t('navbar.toggle_theme') }}</span>
    </a>
    <ul class="dropdown-menu dropdown-menu-end theme-menu" aria-labelledby="bd-theme-text">
      <li class="theme-menu-full">
        <button type="button" class="dropdown-item d-flex align-items-center active" data-bs-theme-value="auto" aria-pressed="true">
          <MonitorSmartphone :size="18" class="theme-icon icon"></MonitorSmartphone>
          {{ $t('navbar.theme_auto') }}
        </button>
        <button type="button" id="bd-theme-random" class="dropdown-item d-flex align-items-center">
          <Shuffle :size="18" class="theme-icon icon"></Shuffle>
          {{ $t('navbar.theme_random') }}
        </button>
      </li>
      <li v-for="(themes, group) in themeGroups" :key="group" class="theme-menu-group">
        <h6 class="dropdown-header">{{ $t('navbar.theme_group_' + group) }}</h6>
        <button v-for="(icon, id) in themes" :key="id" type="button" class="dropdown-item d-flex align-items-center"
                :data-bs-theme-value="id" aria-pressed="false">
          <component :is="icon" :size="18" class="theme-icon icon" />
          {{ $t('navbar.theme_' + id.replaceAll('-', '_')) }}
        </button>
      </li>
    </ul>
  </div>
</template>
