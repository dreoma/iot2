<script setup>
import { computed, onMounted, onUnmounted, ref, watchEffect } from 'vue'
import { fieldLabel, metricEntries, timestamp } from '../telemetry.js'

const props = defineProps({
  readings: { type: Array, required: true },
  fields: { type: Array, default: () => [] },
})

const canvas = ref(null)
const width = ref(0)
const selectedField = ref('')
const selectedReading = ref(null)
const dateTime = new Intl.DateTimeFormat('ru-RU', { dateStyle: 'medium', timeStyle: 'medium' })
const height = 190
const inset = 6
const gridSteps = [0, 0.25, 0.5, 0.75, 1]
const number = new Intl.NumberFormat('ru-RU', { maximumSignificantDigits: 8 })
const scientific = new Intl.NumberFormat('ru-RU', { maximumSignificantDigits: 4, notation: 'scientific' })
function formatNumber(value) {
  const magnitude = Math.abs(value)
  return (magnitude >= 1e7 || (magnitude > 0 && magnitude < 0.001) ? scientific : number).format(value)
}
let observer

const series = computed(() => {
  const values = new Map()
  for (const reading of props.readings) {
    const time = timestamp(reading.received_at)
    if (!Number.isFinite(time)) continue
    for (const [field, value] of metricEntries(reading.data)) {
      if (!Number.isFinite(value)) continue
      if (!values.has(field)) values.set(field, [])
      values.get(field).push({ id: reading.id, date: reading.received_at, time, value })
    }
  }
  for (const points of values.values()) points.sort((a, b) => a.time - b.time || a.id - b.id)
  return values
})

const field = computed(() => series.value.has(selectedField.value)
  ? selectedField.value
  : series.value.keys().next().value)
const points = computed(() => series.value.get(field.value) ?? [])
const unit = computed(() => props.fields.find((item) => item.name === field.value)?.unit)
const activeIndex = computed(() => {
  const index = points.value.findIndex(({ id, date }) => id === selectedReading.value?.id && date === selectedReading.value?.date)
  return index < 0 ? points.value.length - 1 : index
})
const active = computed(() => points.value[activeIndex.value])

const range = computed(() => {
  if (!points.value.length) return null
  const values = points.value.map(({ value }) => value)
  const min = Math.min(...values)
  const max = Math.max(...values)
  const scale = Math.max(Math.abs(min), Math.abs(max)) || 1
  return { min: min / scale, max: max / scale, scale }
})

function yAt(fraction) {
  return inset + fraction * (height - inset * 2)
}

watchEffect(() => {
  if (!canvas.value || !width.value || !range.value) return
  const { min, max, scale } = range.value
  const ratio = window.devicePixelRatio || 1
  const context = canvas.value.getContext('2d')
  if (!context) return
  canvas.value.width = Math.round(width.value * ratio)
  canvas.value.height = Math.round(height * ratio)
  context.scale(ratio, ratio)
  const theme = getComputedStyle(canvas.value)
  context.strokeStyle = theme.getPropertyValue('--line-strong')
  for (const fraction of (min === max ? [0.5] : gridSteps)) {
    context.beginPath()
    context.moveTo(0, yAt(fraction))
    context.lineTo(width.value, yAt(fraction))
    context.stroke()
  }

  const start = points.value[0].time
  const span = points.value.at(-1).time - start
  const coordinates = points.value.map(({ value, time }) => ({
    x: span ? inset + (time - start) / span * (width.value - inset * 2) : width.value / 2,
    y: yAt(min === max ? 0.5 : (max - value / scale) / (max - min)),
  }))

  const accent = theme.getPropertyValue('--accent')
  context.strokeStyle = accent
  context.lineWidth = 2
  context.lineJoin = 'round'
  context.beginPath()
  coordinates.forEach(({ x, y }, index) => {
    if (index === 0) context.moveTo(x, y)
    else context.lineTo(x, y)
  })
  context.stroke()
  context.fillStyle = accent
  coordinates.forEach(({ x, y }, index) => {
    context.beginPath()
    context.arc(x, y, index === activeIndex.value ? 4.5 : 2, 0, Math.PI * 2)
    context.fill()
  })
}, { flush: 'post' })

onMounted(() => {
  observer = new ResizeObserver(([entry]) => { width.value = entry.contentRect.width })
  observer.observe(canvas.value.parentElement)
})
onUnmounted(() => observer?.disconnect())
</script>

<template>
  <section class="telemetry-chart detail-section" aria-label="График показаний">
    <div class="section-heading chart-heading">
      <h2>График показаний</h2>
      <label v-if="series.size > 1" class="field inline-field">
        <span>Показатель</span>
        <select :value="field" @change="selectedField = $event.target.value; selectedReading = null">
          <option v-for="name in series.keys()" :key="name" :value="name">{{ fieldLabel(name) }}</option>
        </select>
      </label>
    </div>
    <p v-if="!active" class="subtle">График появится, когда устройство отправит числовое показание.</p>
    <div v-show="active" class="chart-body">
      <div v-if="active" class="chart-reading">
        <span>{{ fieldLabel(field) }}</span>
        <strong>{{ formatNumber(active.value) }} {{ unit }}</strong>
        <time :datetime="active.date">{{ dateTime.format(active.time) }}</time>
      </div>
      <div class="chart-layout">
        <div v-if="range" class="chart-scale" :class="{ 'chart-scale-flat': range.min === range.max }" aria-hidden="true">
          <span>{{ formatNumber(range.max * range.scale) }}</span>
          <span v-if="range.min !== range.max">{{ formatNumber(range.min * range.scale) }}</span>
        </div>
        <div class="chart-plot">
          <canvas ref="canvas" height="190" role="img" aria-label="Значения показателя по времени"></canvas>
          <div v-if="active" class="chart-dates">
            <time :datetime="points[0].date">{{ dateTime.format(points[0].time) }}</time>
            <time v-if="points[0].time !== points.at(-1).time" :datetime="points.at(-1).date">{{ dateTime.format(points.at(-1).time) }}</time>
          </div>
        </div>
      </div>
      <input v-if="points.length > 1" type="range" min="0" :max="points.length - 1" :value="activeIndex"
        aria-label="Выбрать измерение" :aria-valuetext="`${formatNumber(active.value)} ${unit || ''}, ${dateTime.format(active.time)}`"
        @input="selectedReading = points[$event.target.valueAsNumber]" />
    </div>
  </section>
</template>
