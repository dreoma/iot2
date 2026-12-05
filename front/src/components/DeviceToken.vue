<script setup>
import { ref } from 'vue'
import Icon from './Icon.vue'

const dialog = ref(null)
const credential = ref(null)
function close() {
  credential.value = null
  dialog.value?.close()
}
function open(deviceId, deviceToken) {
  if (!deviceToken) return
  credential.value = { deviceId, deviceToken }
  dialog.value.showModal()
}
defineExpose({ open, close })
</script>

<template>
  <dialog ref="dialog" class="dialog" aria-labelledby="device-token-title" @close="credential = null" @cancel="close">
    <div v-if="credential" class="form-stack">
      <div class="dialog-heading"><div><p class="eyebrow">УСТРОЙСТВО #{{ credential.deviceId }}</p><h2 id="device-token-title">Сохраните токен устройства</h2></div>
        <button type="button" class="icon-button" aria-label="Закрыть и скрыть токен" @click="close"><Icon name="close" /></button></div>
      <p class="form-intro">Токен показан один раз. Сохраните его на устройстве как IOT_DEVICE_TOKEN. После закрытия окна получить его снова нельзя — потребуется выпустить новый.</p>
      <pre class="code-block">{{ credential.deviceToken }}</pre>
      <div class="dialog-actions"><button type="button" class="button primary" @click="close">Сохранил, скрыть токен</button></div>
    </div>
  </dialog>
</template>
