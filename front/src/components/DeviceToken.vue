<script setup>
import { ref } from 'vue'
import Icon from './Icon.vue'

const dialog = ref(null)
const credential = ref(null)
const copyStatus = ref('')
function close() {
  credential.value = null
  dialog.value?.close()
}
function open(deviceId, deviceToken) {
  if (!deviceToken) return
  copyStatus.value = ''
  credential.value = { deviceId, deviceToken }
  dialog.value.showModal()
}
async function copyToken() {
  const currentCredential = credential.value
  if (!currentCredential) return

  let message
  try {
    await navigator.clipboard.writeText(currentCredential.deviceToken)
    message = 'Токен скопирован.'
  } catch {
    message = 'Не удалось скопировать токен. Выделите и скопируйте его вручную.'
  }
  if (credential.value === currentCredential) copyStatus.value = message
}
defineExpose({ open, close })
</script>

<template>
  <dialog ref="dialog" class="dialog" aria-labelledby="device-token-title" @close="credential = null" @cancel="close">
    <div v-if="credential" class="form-stack">
      <div class="dialog-heading"><div><p class="eyebrow">УСТРОЙСТВО #{{ credential.deviceId }}</p><h2 id="device-token-title">Сохраните токен устройства</h2></div>
        <button type="button" class="icon-button" aria-label="Закрыть и скрыть токен" @click="close"><Icon name="close" /></button></div>
      <p class="form-intro">Токен показан один раз. Сохраните его на устройстве как IOT_DEVICE_TOKEN. После закрытия окна получить его снова нельзя — потребуется выпустить новый.</p>
      <div>
        <div class="code-heading">
          <button type="button" class="text-button" @click="copyToken"><Icon name="copy" :size="15" />Скопировать токен</button>
        </div>
        <pre class="code-block">{{ credential.deviceToken }}</pre>
        <div class="subtle" role="status">{{ copyStatus }}</div>
      </div>
      <div class="dialog-actions"><button type="button" class="button primary" @click="close">Сохранил, скрыть токен</button></div>
    </div>
  </dialog>
</template>
