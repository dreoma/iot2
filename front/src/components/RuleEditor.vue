<script setup>
import { computed, ref, watch } from 'vue'
import { errorMessage, request } from '../api.js'
import { knownFields, operators, ruleCondition } from '../device-config.js'
import Icon from './Icon.vue'
const props = defineProps({ token: { type: String, required: true }, devices: { type: Array, required: true } })
const emit = defineEmits(['saved', 'auth-error'])
const dialog = ref(null)
const editing = ref(null)
const deviceId = ref('')
const field = ref('')
const operator = ref('gt')
const threshold = ref('30')
const intervalUnits = [{ seconds: 60, label: 'Минуты' }, { seconds: 3600, label: 'Часы' }, { seconds: 1, label: 'Секунды' }]
const maxIntervalSeconds = 604800
const interval = ref('')
const intervalUnit = ref(60)
const message = ref('')
const enabled = ref(true)
const busy = ref(false)
const error = ref('')
const device = computed(() => props.devices.find((d) => d.id === Number(deviceId.value)))
const fields = computed(() => knownFields(device.value))
const fieldType = computed(() => fields.value.find((f) => f.name === field.value)?.type)
const allowedOperators = computed(() => fieldType.value && fieldType.value !== 'number' ? operators.filter((op) => op.id === 'changed') : operators)
const preview = computed(() => ruleCondition({ field: field.value || 'field', operator: operator.value, threshold: threshold.value || '0' }))
watch(allowedOperators, (options) => { if (!options.some((op) => op.id === operator.value)) operator.value = options[0].id })
function open(selectedDevice = null, rule = null) {
  editing.value = rule
  deviceId.value = rule?.device_id ?? selectedDevice?.id ?? props.devices[0]?.id ?? ''
  field.value = rule?.field ?? knownFields(selectedDevice || props.devices[0])[0]?.name ?? ''
  operator.value = rule?.operator || 'gt'
  threshold.value = String(rule?.threshold ?? 30)
  const seconds = rule?.notification_interval_seconds ?? 0
  intervalUnit.value = !seconds ? 60 : seconds % 3600 === 0 ? 3600 : seconds % 60 === 0 ? 60 : 1
  interval.value = seconds ? seconds / intervalUnit.value : ''
  message.value = rule?.message || ''
  enabled.value = rule?.enabled ?? true
  error.value = ''
  dialog.value.showModal()
}
function changeDevice() {
  field.value = fields.value[0]?.name || ''
}
async function save() {
  if (busy.value) return
  error.value = ''
  if (!device.value || !field.value.trim() || !message.value.trim()) { error.value = 'Выберите устройство, поле и текст уведомления.'; return }
  const value = Number(threshold.value)
  if (operator.value !== 'changed' && (String(threshold.value).trim() === '' || !Number.isFinite(value) || (operator.value === 'delta' && value <= 0))) {
    error.value = operator.value === 'delta' ? 'Изменение должно быть больше нуля.' : 'Введите числовой порог.'; return
  }
  const amount = Number(interval.value)
  const intervalSeconds = amount * intervalUnit.value
  if (interval.value !== '' && (!Number.isInteger(amount) || amount < 1 || intervalSeconds > maxIntervalSeconds)) {
    error.value = 'Укажите целый положительный интервал до 7 дней.'
    return
  }
  const currentToken = props.token
  busy.value = true
  try {
    const result = await request(editing.value ? `/rules/${editing.value.id}` : '/rules', {
      token: currentToken, method: editing.value ? 'PUT' : 'POST',
      body: { device_id: device.value.id, field: field.value.trim(), operator: operator.value,
        ...(operator.value !== 'changed' && { threshold: value }), message: message.value.trim(),
        enabled: enabled.value, notification_interval_seconds: intervalSeconds },
    })
    if (currentToken !== props.token) return
    dialog.value.close()
    emit('saved', result, Boolean(editing.value))
  } catch (cause) {
    if (cause.status === 401) emit('auth-error', cause, currentToken)
    else error.value = errorMessage(cause, { 400: 'Проверьте условие и текст уведомления.', 404: 'Устройство или правило больше недоступно.', 503: 'База правил недоступна. Попробуйте ещё раз.' })
  } finally { busy.value = false }
}
defineExpose({ open, close: () => dialog.value?.close() })
</script>

<template>
  <dialog ref="dialog" class="dialog rule-dialog" aria-labelledby="rule-editor-title" @cancel="busy && $event.preventDefault()">
    <form class="form-stack" @submit.prevent="save">
      <div class="dialog-heading"><div><h2 id="rule-editor-title">{{ editing ? 'Изменить правило' : 'Новое правило' }}</h2></div><button type="button" class="icon-button" aria-label="Закрыть" :disabled="busy" @click="dialog.close()"><Icon name="close" /></button></div>
      <p class="form-intro">Когда условие выполнится, отправим уведомление в подключённые каналы.</p>
      <label class="field"><span>Устройство</span><select v-model="deviceId" required :disabled="busy" @change="changeDevice"><option v-for="item in devices" :key="item.id" :value="item.id">{{ item.name }} · #{{ item.id }}</option></select></label>
      <div class="condition-builder">
        <div class="section-heading"><h3>Условие срабатывания</h3><span class="mono-label">IF</span></div>
        <label class="field"><span>Поле телеметрии</span><input v-model="field" list="rule-fields" placeholder="temperature" maxlength="100" required :disabled="busy" /><datalist id="rule-fields"><option v-for="item in fields" :key="item.name" :value="item.name">{{ item.type }} {{ item.unit }}</option></datalist><small v-if="!fields.length">Введите ключ из JSON, который отправляет устройство.</small></label>
        <div class="form-columns condition-values"><label class="field"><span>Условие</span><select v-model="operator" :disabled="busy"><option v-for="op in allowedOperators" :key="op.id" :value="op.id">{{ op.label }} {{ op.id === 'changed' ? '' : `(${op.symbol})` }}</option></select></label>
          <label v-if="operator !== 'changed'" class="field"><span>{{ operator === 'delta' ? 'Величина изменения' : 'Порог' }}</span><input v-model="threshold" type="number" step="any" :min="operator === 'delta' ? 0.000001 : undefined" required :disabled="busy" /></label></div>
        <div class="condition-preview">{{ preview }}</div>
        <p class="subtle">{{ operator === 'changed' ? 'Срабатывает при изменении значения между измерениями.' : operator === 'delta' ? 'Срабатывает, когда разница между измерениями достигает указанного значения.' : 'Без интервала правило срабатывает при переходе через порог.' }}</p>
      </div>
      <div>
        <div class="form-columns condition-values">
          <label class="field"><span>Интервал между уведомлениями</span>
            <input v-model="interval" type="number" min="1" :max="maxIntervalSeconds / intervalUnit" step="1"
              placeholder="По умолчанию" aria-describedby="rule-interval-hint" :disabled="busy" />
          </label>
          <label class="field"><span>Единица времени</span>
            <select v-model="intervalUnit" :disabled="busy">
              <option v-for="unit in intervalUnits" :key="unit.seconds" :value="unit.seconds">{{ unit.label }}</option>
            </select>
          </label>
        </div>
        <p id="rule-interval-hint" class="subtle rule-interval">После первого предупреждения следующее придёт на новом показании, если условие выполнено и интервал прошёл.</p>
      </div>
      <label class="field"><span>Текст уведомления</span><textarea v-model="message" placeholder="Температура в серверной выше нормы" rows="3" maxlength="2000" required :disabled="busy"></textarea></label>
      <label class="checkbox"><input v-model="enabled" type="checkbox" :disabled="busy" /><span>Правило включено</span></label>
      <p v-if="device && !device.notifications_enabled" class="message">У этого устройства отключены уведомления. Включите их в настройках устройства, чтобы правило работало.</p>
      <p v-if="error" class="message error" role="alert">{{ error }}</p>
      <div class="dialog-actions"><button type="button" class="button secondary" :disabled="busy" @click="dialog.close()">Отмена</button><button class="button primary" :disabled="busy || !devices.length">{{ busy ? 'Сохранение…' : editing ? 'Сохранить правило' : 'Создать правило' }}</button></div>
    </form>
  </dialog>
</template>
