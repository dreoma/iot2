<script setup>
import { computed } from 'vue'
import { appearanceFor } from '../device-config.js'
import Icon from './Icon.vue'

const props = defineProps({ device: { type: Object, required: true } })
const appearance = computed(() => appearanceFor(props.device))
</script>

<template>
  <span class="device-glyph" :title="appearance.label" role="img" :aria-label="appearance.label">
    <Icon :name="appearance.icon" :size="28" />
  </span>
</template>
