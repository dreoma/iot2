<script setup>
import { ref } from 'vue'
import { ruleCondition } from '../device-config.js'
import Icon from './Icon.vue'
defineProps({ rules: { type: Array, required: true }, devices: { type: Array, required: true }, busyId: { type: Number, default: null }, showDevice: Boolean })
defineEmits(['edit', 'toggle', 'remove'])
const confirming = ref(null)
function intervalLabel(seconds) {
  if (seconds % 3600 === 0) return `${seconds / 3600} ч`
  if (seconds % 60 === 0) return `${seconds / 60} мин`
  return `${seconds} с`
}
</script>

<template>
  <div class="rule-list">
    <article v-for="rule in rules" :key="rule.id" class="rule-card" :class="{ 'is-disabled': !rule.enabled }">
      <div class="rule-card-heading"><span v-if="showDevice" class="rule-device">{{ devices.find((d) => d.id === rule.device_id)?.name || `Устройство #${rule.device_id}` }}</span>
        <label class="toggle-control"><input type="checkbox" role="switch" :checked="rule.enabled" :disabled="busyId === rule.id" :aria-label="`${rule.enabled ? 'Выключить' : 'Включить'} правило ${rule.id}`" @change="$emit('toggle', rule)" /><span>{{ rule.enabled ? 'Включено' : 'Выключено' }}</span></label></div>
      <h3 class="rule-expression">{{ ruleCondition(rule) }}</h3>
      <p class="rule-message">{{ rule.message }}</p>
      <p v-if="rule.notification_interval_seconds > 0" class="subtle rule-interval">Интервал между уведомлениями {{ intervalLabel(rule.notification_interval_seconds) }}</p>
      <div v-if="confirming === rule.id" class="delete-confirm"><span>Удалить это правило?</span><button type="button" class="text-button danger" :disabled="busyId === rule.id" @click="$emit('remove', rule); confirming = null">Удалить</button><button type="button" class="text-button" :disabled="busyId === rule.id" @click="confirming = null">Отмена</button></div>
      <div v-else class="rule-actions"><span class="subtle">{{ rule.operator === 'changed' ? 'При изменении значения' : rule.operator === 'delta' ? 'По разнице измерений' : rule.notification_interval_seconds > 0 ? 'Пока порог нарушен' : 'При пересечении порога' }}</span><button type="button" class="text-button" :disabled="busyId === rule.id" @click="$emit('edit', rule)"><Icon name="edit" :size="15" />Изменить</button><button type="button" class="icon-button danger" :aria-label="`Удалить правило ${rule.id}`" :disabled="busyId === rule.id" @click="confirming = rule.id"><Icon name="trash" :size="16" /></button></div>
    </article>
  </div>
</template>
