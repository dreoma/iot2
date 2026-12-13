<script setup>
import { computed, nextTick, ref } from 'vue'
import { errorMessage, request } from '../api.js'
import { fieldTypes, ownsDevice, protocols, publicDevice, sampleData } from '../device-config.js'
import Icon from './Icon.vue'

const props = defineProps({ token: { type: String, required: true }, profile: Object })
const emit = defineEmits(['saved', 'removed', 'auth-error'])
const dialog = ref(null)
const editing = ref(null)
const confirmingRemoval = ref(false)
const deleteButton = ref(null)
const cancelDeleteButton = ref(null)
const name = ref('')
const protocol = ref('http-json')
const notifications = ref(true)
const fields = ref([])
const busy = ref(false)
const error = ref('')
let fieldId = 0
const presets = [
  { name: 'temperature', type: 'number', unit: '°C', label: 'Температура' },
  { name: 'humidity', type: 'number', unit: '%', label: 'Влажность' },
  { name: 'voltage', type: 'number', unit: 'V', label: 'Напряжение' },
  { name: 'active', type: 'boolean', unit: '', label: 'Состояние' },
]
const schema = computed(() => fields.value.map(({ key, ...field }) => ({ ...field, name: field.name.trim(), unit: field.unit.trim() })))
const preview = computed(() => JSON.stringify({ device_id: editing.value?.id ?? '<после создания>', data: sampleData(schema.value.filter((f) => f.name)),
  ...(protocol.value === 'https-encrypted' && { device_token: '<IOT_DEVICE_TOKEN>' }),
}, null, 2))
function addField(preset = {}) {
  if (fields.value.length >= 32) return
  fields.value.push({ key: ++fieldId, name: '', type: 'number', unit: '', required: true, ...preset })
}
function open(device = null) {
  editing.value = device
  confirmingRemoval.value = false
  name.value = device?.name || ''
  protocol.value = device?.api_protocol || 'http-json'
  notifications.value = device?.notifications_enabled ?? true
  fields.value = (device?.telemetry_fields || []).map((field) => ({ required: true, unit: '', ...field, key: ++fieldId }))
  error.value = ''
  dialog.value.showModal()
}
async function confirmRemoval(confirming) {
  confirmingRemoval.value = confirming
  error.value = ''
  await nextTick()
  const button = confirming ? cancelDeleteButton.value : deleteButton.value
  button?.focus()
}
async function remove() {
  const device = editing.value
  if (busy.value || !confirmingRemoval.value || !ownsDevice(device, props.profile)) return
  const currentToken = props.token
  busy.value = true
  error.value = ''
  try {
    await request(`/devices/${device.id}`, { method: 'DELETE', token: currentToken })
    if (currentToken !== props.token) return
    dialog.value.close()
    emit('removed', device.id)
  } catch (cause) {
    if (cause.status === 401) emit('auth-error', cause, currentToken)
    else error.value = errorMessage(cause, { 404: 'Устройство больше недоступно.' })
  } finally { busy.value = false }
}
async function save() {
  if (busy.value) return
  error.value = ''
  if (!name.value.trim()) { error.value = 'Введите название устройства.'; return }
  if (new TextEncoder().encode(name.value.trim()).length > 200) { error.value = 'Название должно занимать не больше 200 байт.'; return }
  const names = schema.value.map((field) => field.name)
  if (names.some((field) => !/^[A-Za-z_][A-Za-z0-9_]{0,63}$/.test(field))) {
    error.value = 'Ключ поля: латинские буквы, цифры и _. Начните с буквы или _. До 64 символов.'; return
  }
  if (new Set(names).size !== names.length) { error.value = 'Имена полей не должны повторяться.'; return }
  if (schema.value.some((f) => new TextEncoder().encode(f.unit).length > 32)) { error.value = 'Сократите единицы измерения до 32 байт.'; return }
  const currentToken = props.token
  busy.value = true
  try {
    const saved = await request(editing.value ? `/devices/${editing.value.id}` : '/devices', {
      method: editing.value ? 'PUT' : 'POST', token: currentToken,
      body: { name: name.value.trim(), api_protocol: protocol.value, telemetry_fields: schema.value, notifications_enabled: notifications.value },
    })
    if (currentToken !== props.token) return
    dialog.value.close()
    emit('saved', publicDevice(saved), Boolean(editing.value), editing.value ? null : saved.device_token)
  } catch (cause) {
    if (cause.status === 401) emit('auth-error', cause, currentToken)
    else error.value = errorMessage(cause, { 400: 'Проверьте название и схему полей.', 409: 'Не удалось сохранить устройство. Проверьте данные.' })
  } finally { busy.value = false }
}
defineExpose({ open, close: () => dialog.value?.close() })
</script>

<template>
  <dialog ref="dialog" class="dialog device-dialog" :aria-labelledby="confirmingRemoval ? 'device-delete-title' : 'device-editor-title'" @cancel="busy && $event.preventDefault()">
    <form v-show="!confirmingRemoval" class="form-stack" @submit.prevent="save">
      <div class="dialog-heading"><div><h2 id="device-editor-title">{{ editing ? 'Настроить устройство' : 'Новое устройство' }}</h2></div>
        <button type="button" class="icon-button" aria-label="Закрыть" :disabled="busy" @click="dialog.close()"><Icon name="close" /></button></div>
      <div class="form-columns">
        <label class="field"><span>Название устройства <span class="required">*</span></span><input v-model="name" placeholder="Например, датчик в серверной" maxlength="200" required autofocus :disabled="busy" /></label>
        <label class="field"><span>API подключения</span><select v-model="protocol" :disabled="busy"><option v-for="p in protocols" :key="p.id" :value="p.id">{{ p.label }}</option></select><small>{{ protocols.find((p) => p.id === protocol)?.detail }}</small></label>
      </div>
      <section class="schema-editor" aria-labelledby="fields-title">
        <div class="section-heading"><h3 id="fields-title">Поля телеметрии</h3></div>
        <div class="preset-list"><span>Быстро добавить:</span><button v-for="preset in presets" :key="preset.name" type="button" class="preset-button" :disabled="busy || fields.length >= 32 || fields.some((f) => f.name === preset.name)" @click="addField({ name: preset.name, type: preset.type, unit: preset.unit })">+ {{ preset.label }}</button></div>
        <div v-if="fields.length" class="schema-rows">
          <div v-for="(field, index) in fields" :key="field.key" class="schema-row">
            <label class="field"><span>Ключ поля</span><input v-model="field.name" :aria-label="`Ключ поля ${index + 1}`" placeholder="temperature" maxlength="64" :disabled="busy" required /></label>
            <label class="field"><span>Тип</span><select v-model="field.type" :aria-label="`Тип поля ${index + 1}`" :disabled="busy"><option v-for="type in fieldTypes" :key="type.id" :value="type.id">{{ type.label }}</option></select></label>
            <label class="field"><span>Единица</span><input v-model="field.unit" :aria-label="`Единица поля ${index + 1}`" placeholder="°C" maxlength="32" :disabled="busy" /></label>
            <label class="checkbox schema-required" :title="'Обязательное поле'"><input v-model="field.required" type="checkbox" :disabled="busy" :aria-label="`Поле ${index + 1} обязательно`" /><span>Обяз.</span></label>
            <button type="button" class="icon-button remove-field" :aria-label="`Удалить поле ${index + 1}`" :disabled="busy" @click="fields.splice(index, 1)"><Icon name="close" :size="17" /></button>
          </div>
        </div>
        <p v-else class="schema-empty">Без схемы устройство может отправлять любые поля.</p>
        <button type="button" class="text-button add-field" :disabled="busy || fields.length >= 32" @click="addField()">+ Добавить поле</button>
        <p v-if="fields.length" class="subtle schema-hint">Сервер проверяет типы, обязательные поля и отклоняет незнакомые ключи.</p>
      </section>
      <details class="payload-preview"><summary>Предпросмотр данных <span>JSON</span></summary><pre>{{ preview }}</pre><p v-if="protocol === 'https-encrypted'" class="subtle">Для прямого HTTPS API этот JSON шифруется AES-256-GCM и передаётся в поле payload.</p></details>
      <label class="checkbox"><input v-model="notifications" type="checkbox" :disabled="busy" /><span>Разрешить уведомления по правилам</span></label>
      <p v-if="error" class="message error" role="alert">{{ error }}</p>
      <div class="dialog-actions">
        <button v-if="ownsDevice(editing, profile)" ref="deleteButton" type="button" class="button secondary danger device-delete-button" :disabled="busy" @click="confirmRemoval(true)"><Icon name="trash" :size="17" />Удалить устройство</button>
        <button type="button" class="button secondary" :disabled="busy" @click="dialog.close()">Отмена</button>
        <button class="button primary" :disabled="busy">{{ busy ? 'Сохранение…' : editing ? 'Сохранить изменения' : 'Создать устройство' }}</button>
      </div>
    </form>
    <div v-if="confirmingRemoval" class="form-stack">
      <div class="dialog-heading"><h2 id="device-delete-title">Удалить устройство?</h2></div>
      <p>Устройство «{{ editing.name }}» и его показания будут удалены без возможности восстановления.</p>
      <p v-if="error" class="message error" role="alert">{{ error }}</p>
      <div class="dialog-actions">
        <button ref="cancelDeleteButton" type="button" class="button secondary" :disabled="busy" @click="confirmRemoval(false)">Отмена</button>
        <button type="button" class="button secondary danger" :disabled="busy" @click="remove">{{ busy ? 'Удаление…' : 'Удалить устройство' }}</button>
      </div>
    </div>
  </dialog>
</template>
