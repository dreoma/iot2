<script setup>
import { computed, onMounted, onUnmounted, ref } from 'vue'
import { errorMessage, request, session } from './api.js'
import { displayDate, displayValue, fieldLabel, metricEntries, timestamp } from './telemetry.js'
import { connectionFor, fieldTypes, knownFields, ownsDevice, protocolFor, publicDevice } from './device-config.js'
import AuthPanel from './components/AuthPanel.vue'
import DeviceCard from './components/DeviceCard.vue'
import DeviceGlyph from './components/DeviceGlyph.vue'
import DeviceEditor from './components/DeviceEditor.vue'
import DeviceToken from './components/DeviceToken.vue'
import RuleEditor from './components/RuleEditor.vue'
import RuleList from './components/RuleList.vue'
import TelemetryChart from './components/TelemetryChart.vue'
import ReadingTable from './components/ReadingTable.vue'
import Icon from './components/Icon.vue'

const nav = [
  { id: 'overview', label: 'Обзор', icon: 'grid' },
  { id: 'devices', label: 'Устройства', icon: 'devices' },
  { id: 'rules', label: 'Правила', icon: 'rules' },
  { id: 'telemetry', label: 'Телеметрия', icon: 'activity' },
]
const filters = [{ id: 'all', label: 'Все устройства' }, { id: 'with-data', label: 'С данными' }, { id: 'empty', label: 'Ожидают данные' }]
const token = ref(session.read())
const profile = ref(null)
const devices = ref([])
const rules = ref([])
const rulesReady = ref(false)
const view = ref('overview')
const selectedId = ref(null)
const detailTab = ref('monitor')
const query = ref('')
const filter = ref('all')
const ruleDevice = ref('all')
const loading = ref(false)
const syncError = ref('')
const ruleError = ref('')
const ruleBusy = ref(null)
const updatedAt = ref(null)
const accountError = ref('')
const logoutBusy = ref(false)
const toast = ref('')
const drawer = ref(false)
const deviceEditor = ref(null)
const deviceToken = ref(null)
const credentialBusy = ref(null)
const credentialError = ref('')
const ruleEditor = ref(null)
let poll, toastTimeout
let revision = 0

const activeRules = computed(() => rules.value.filter((r) => r.enabled).length)
const search = computed(() => query.value.trim().toLocaleLowerCase('ru'))
const matchingDevices = computed(() => devices.value.filter((d) => d.name.toLocaleLowerCase('ru').includes(search.value) || String(d.id) === search.value))
const visibleDevices = computed(() => matchingDevices.value.filter((d) => filter.value === 'all' || Boolean(d.telemetry?.length) === (filter.value === 'with-data')))
const readings = computed(() => matchingDevices.value.flatMap((d) => (d.telemetry || []).slice(0, 30).map((r) => ({ ...r, deviceId: d.id, deviceName: d.name }))).sort((a, b) => timestamp(b.received_at) - timestamp(a.received_at)).slice(0, 30))
const activeDevice = computed(() => devices.value.find((d) => d.id === selectedId.value))
const activeReading = computed(() => activeDevice.value?.telemetry?.[0])
const metrics = computed(() => metricEntries(activeReading.value?.data).map(([key, value]) => ({ key, value, unit: activeDevice.value?.telemetry_fields?.find((f) => f.name === key)?.unit || '' })))
const deviceRules = computed(() => rules.value.filter((r) => r.device_id === selectedId.value))
const filteredRules = computed(() => rules.value.filter((r) => (ruleDevice.value === 'all' || r.device_id === Number(ruleDevice.value)) &&
  (!search.value || `${r.field} ${r.message} ${devices.value.find((d) => d.id === r.device_id)?.name || ''}`.toLocaleLowerCase('ru').includes(search.value))))
const connection = computed(() => activeDevice.value ? connectionFor(activeDevice.value) : null)
const title = computed(() => nav.find((item) => item.id === view.value)?.label || 'Обзор')

function navigate(page) {
  view.value = page; selectedId.value = null; query.value = ''; filter.value = 'all'; drawer.value = false
  window.scrollTo(0, 0)
}
function openDevice(id) { selectedId.value = id; detailTab.value = 'monitor'; drawer.value = false; window.scrollTo(0, 0) }
function notify(message) {
  toast.value = message; window.clearTimeout(toastTimeout)
  toastTimeout = window.setTimeout(() => { toast.value = '' }, 4500)
}
function clearSession() {
  revision++; deviceEditor.value?.close(); ruleEditor.value?.close(); deviceToken.value?.close()
  token.value = ''; session.write(''); devices.value = []; rules.value = []; rulesReady.value = false
  profile.value = null; updatedAt.value = null; syncError.value = ''; ruleError.value = ''; accountError.value = ''; loading.value = false
  credentialError.value = ''
  navigate('overview')
}
function handlePrivateError(error, currentToken) {
  if (currentToken !== token.value) return true
  if (error.status !== 401) return false
  clearSession(); notify('Сессия завершилась. Войдите снова.'); return true
}
async function refresh() {
  if (!token.value || loading.value) return
  const currentToken = token.value, currentRevision = revision
  loading.value = true
  try {
    const pending = [request('/devices', { token: currentToken })]
    if (!profile.value) pending.push(request('/users', { token: currentToken }))
    const [list, users] = await Promise.all(pending)
    if (currentToken !== token.value || currentRevision !== revision) return
    devices.value = list.map(publicDevice)
    if (users) profile.value = users[0] || null
    updatedAt.value = new Date().toISOString(); syncError.value = ''
    try {
      const lists = await Promise.all(list.map((d) => request(`/devices/${d.id}/rules`, { token: currentToken })))
      if (currentToken !== token.value || currentRevision !== revision) return
      rules.value = lists.flat().sort((a, b) => b.id - a.id); rulesReady.value = true; ruleError.value = ''
    } catch (error) {
      if (!handlePrivateError(error, currentToken) && currentRevision === revision) ruleError.value = 'Не удалось загрузить правила. ' + errorMessage(error)
    }
  } catch (error) {
    if (!handlePrivateError(error, currentToken)) syncError.value = errorMessage(error)
  } finally { if (currentToken === token.value) loading.value = false }
}
function signedIn(value) { token.value = value; session.write(value); refresh() }
async function logout() {
  const currentToken = token.value
  deviceToken.value?.close()
  logoutBusy.value = true; accountError.value = ''
  try { await request('/auth/logout', { token: currentToken, method: 'POST' }); if (currentToken === token.value) clearSession() }
  catch (error) { if (!handlePrivateError(error, currentToken)) accountError.value = errorMessage(error) }
  finally { logoutBusy.value = false }
}
function deviceSaved(device, editing, issuedToken) {
  revision++
  const previous = devices.value.find((d) => d.id === device.id)
  const saved = { ...publicDevice(device), telemetry: previous?.telemetry || device.telemetry || [] }
  devices.value = editing ? devices.value.map((d) => d.id === device.id ? saved : d) : [...devices.value, saved]
  if (!editing) { view.value = 'devices'; openDevice(device.id); detailTab.value = 'connection' }
  if (!editing && !logoutBusy.value) deviceToken.value?.open(device.id, issuedToken)
  notify(editing ? 'Настройки устройства сохранены.' : 'Устройство создано. Можно отправлять данные и добавлять правила.')
}
function deviceRemoved(id) {
  revision++
  devices.value = devices.value.filter((device) => device.id !== id)
  rules.value = rules.value.filter((rule) => rule.device_id !== id)
  if (ruleDevice.value === id) ruleDevice.value = 'all'
  if (selectedId.value === id) selectedId.value = null
  notify('Устройство удалено.')
}
async function mutateCredentials(device, revoke = false) {
  if (credentialBusy.value !== null || logoutBusy.value || !ownsDevice(device, profile.value)) return
  const currentToken = token.value
  credentialBusy.value = device.id; credentialError.value = ''; revision++
  deviceToken.value?.close()
  try {
    const result = await request(`/devices/${device.id}/credentials`, {
      token: currentToken, method: revoke ? 'DELETE' : 'POST',
    })
    if (currentToken !== token.value) return
    revision++
    devices.value = devices.value.map((d) => d.id === device.id ? { ...publicDevice(d), credentials_configured: !revoke } : d)
    if (!revoke && !logoutBusy.value) deviceToken.value?.open(result.device_id, result.device_token)
    notify(revoke ? 'Токен отозван. Приём данных остановлен.' : 'Новый токен выпущен. Обновите его на устройстве.')
  } catch (error) {
    if (!handlePrivateError(error, currentToken)) credentialError.value = errorMessage(error, {
      403: 'Управлять токеном может только владелец устройства.', 404: 'Устройство больше недоступно. Обновите список.',
    })
  } finally { credentialBusy.value = null }
}
function showRule(device = null, rule = null) {
  if (!devices.value.length) { deviceEditor.value.open(); return }
  ruleEditor.value.open(device, rule)
}
function editRule(rule) { showRule(devices.value.find((d) => d.id === rule.device_id), rule) }
function ruleSaved(rule, editing) {
  revision++; rules.value = [rule, ...rules.value.filter((r) => r.id !== rule.id)]; rulesReady.value = true
  ruleError.value = ''; notify(editing ? 'Правило обновлено.' : 'Правило добавлено к устройству.')
}
async function mutateRule(rule, remove = false) {
  if (ruleBusy.value !== null) return
  const currentToken = token.value
  ruleBusy.value = rule.id; ruleError.value = ''; revision++
  try {
    const result = await request(`/rules/${rule.id}`, {
      token: currentToken, method: remove ? 'DELETE' : 'PUT',
      ...(!remove && { body: { device_id: rule.device_id, field: rule.field, operator: rule.operator,
        threshold: rule.threshold, message: rule.message, enabled: !rule.enabled } }),
    })
    if (currentToken !== token.value) return
    rules.value = remove ? rules.value.filter((r) => r.id !== rule.id) : rules.value.map((r) => r.id === rule.id ? result : r)
    notify(remove ? 'Правило удалено.' : result.enabled ? 'Правило включено.' : 'Правило выключено.')
  } catch (error) { if (!handlePrivateError(error, currentToken)) ruleError.value = errorMessage(error, { 404: 'Правило больше недоступно. Обновите список.' }) }
  finally { ruleBusy.value = null }
}
async function copyConnection() {
  try { await navigator.clipboard.writeText(connection.value.command); notify('Пример запроса скопирован.') }
  catch { notify('Не удалось скопировать. Выделите пример запроса вручную.') }
}
function shortcut(event) {
  if ((event.metaKey || event.ctrlKey) && event.key.toLowerCase() === 'k' && token.value) {
    event.preventDefault(); document.querySelector('.search input')?.focus()
  }
}
function refreshWhenVisible() { if (!document.hidden) refresh() }
onMounted(() => { window.addEventListener('keydown', shortcut); refresh(); poll = window.setInterval(refreshWhenVisible, 15000); document.addEventListener('visibilitychange', refreshWhenVisible) })
onUnmounted(() => { window.removeEventListener('keydown', shortcut); window.clearInterval(poll); window.clearTimeout(toastTimeout); document.removeEventListener('visibilitychange', refreshWhenVisible) })
</script>

<template>
  <header class="topbar">
    <div class="brand-row"><button v-if="token" class="icon-button menu-button" type="button" aria-label="Меню" :aria-expanded="drawer" aria-controls="navigation" @click="drawer = !drawer"><Icon name="menu" /></button>
      <a class="brand" href="/app/" @click.prevent="navigate('overview')"><span class="brand-mark"><Icon name="activity" :size="19" /></span><span>iot-platform</span></a></div>
    <div v-if="token" class="topbar-search"><label class="search"><Icon name="search" :size="18" /><input v-model="query" type="search" :placeholder="view === 'rules' ? 'Поиск правил и устройств' : 'Поиск устройств'" aria-label="Поиск" @input="selectedId = null" /></label></div>
    <div v-if="token" class="topbar-account"><span class="account-name">{{ profile?.mail || 'Загрузка…' }}</span><button class="icon-button" type="button" aria-label="Выйти" title="Выйти" :disabled="logoutBusy" @click="logout"><Icon name="logout" :size="18" /></button></div>
  </header>
  <AuthPanel v-if="!token" @signed-in="signedIn" />
  <div v-else class="workspace">
    <button v-if="drawer" type="button" class="drawer-overlay" aria-label="Закрыть меню" @click="drawer = false"></button>
    <aside class="sidebar" :class="{ 'is-open': drawer }">
      <nav id="navigation" aria-label="Разделы">
        <button v-for="item in nav" :key="item.id" class="nav-item" type="button"
          :aria-current="view === item.id ? 'page' : undefined" @click="navigate(item.id)">
          <Icon :name="item.icon" :size="18" />{{ item.label }}
        </button>
      </nav>
    </aside>
    <main class="dashboard"><div class="content">
      <p v-if="accountError" class="message error" role="alert">{{ accountError }}</p>
      <div v-if="syncError" class="message error status-banner" role="alert"><span>{{ syncError }}</span><button class="text-button" type="button" @click="refresh">Повторить</button></div>
      <template v-if="selectedId !== null">
        <button type="button" class="text-button back-button" @click="selectedId = null">← {{ title }}</button>
        <template v-if="activeDevice">
          <div class="page-heading">
            <div class="device-detail-identity"><DeviceGlyph :device="activeDevice" /><h1>{{ activeDevice.name }}</h1></div>
            <button type="button" class="button secondary" @click="deviceEditor.open(activeDevice)"><Icon name="settings" :size="17" />Настроить</button>
          </div>
          <div class="tabs detail-tabs" aria-label="Разделы устройства"><button type="button" :aria-pressed="detailTab === 'monitor'" @click="detailTab = 'monitor'">Мониторинг</button><button type="button" :aria-pressed="detailTab === 'connection'" @click="detailTab = 'connection'">Подключение и поля</button><button type="button" :aria-pressed="detailTab === 'rules'" @click="detailTab = 'rules'">Правила</button></div>
          <template v-if="detailTab === 'monitor'">
            <div class="section-heading"><h2>Последнее измерение</h2><span v-if="activeReading" class="subtle">{{ displayDate(activeReading.received_at) }}</span></div>
            <div v-if="metrics.length" class="metric-grid"><article v-for="metric in metrics" :key="metric.key" class="metric-card"><span class="subtle">{{ fieldLabel(metric.key) }}</span><strong>{{ displayValue(metric.value) }}<small>{{ metric.unit }}</small></strong></article></div>
            <p v-else-if="activeReading" class="subtle">Нет показателей для сводки.</p>
            <div v-else class="empty-state compact"><h3>Показаний пока нет</h3><p>Подключите устройство и отправьте первое измерение.</p><button type="button" class="button secondary" @click="detailTab = 'connection'">Как подключить</button></div>
            <TelemetryChart v-if="activeReading" :key="activeDevice.id" :readings="activeDevice.telemetry" :fields="activeDevice.telemetry_fields" />
            <details v-if="activeReading" class="detail-section payload-preview">
              <summary>Таблица измерений</summary>
              <ReadingTable :readings="activeDevice.telemetry.slice(0, 30)" />
            </details>
          </template>
          <template v-else-if="detailTab === 'connection'">
            <section class="terminal-panel credential-panel">
              <div class="panel-header"><span>Токен устройства</span><span class="mono-label">{{ activeDevice.credentials_configured ? 'Настроен' : 'Не настроен' }}</span></div>
              <div class="panel-body">
                <p class="form-intro">Для приёма данных нужен отдельный токен устройства. Новый токен заменяет предыдущий; отзыв останавливает приём данных.</p>
                <div v-if="ownsDevice(activeDevice, profile)" class="credential-actions">
                  <button type="button" class="button secondary" :disabled="credentialBusy !== null || logoutBusy" @click="mutateCredentials(activeDevice)">{{ credentialBusy === activeDevice.id ? 'Выполняем…' : 'Выпустить новый токен' }}</button>
                  <button type="button" class="button secondary" :disabled="credentialBusy !== null || logoutBusy || !activeDevice.credentials_configured" @click="mutateCredentials(activeDevice, true)">Отозвать токен</button>
                </div>
                <p v-else class="subtle">Управлять токеном может только владелец устройства.</p>
                <p v-if="credentialError" class="message error" role="alert">{{ credentialError }}</p>
              </div>
            </section>
            <div class="connection-grid"><section class="terminal-panel"><div class="panel-header"><span>Подключение</span><span class="mono-label">{{ protocolFor(activeDevice).label }}</span></div><div class="panel-body"><h2>Подключение устройства</h2><p class="form-intro">{{ protocolFor(activeDevice).detail }}</p><div class="endpoint-line"><span>POST</span><code>{{ connection.url }}</code></div><p v-if="activeDevice.api_protocol === 'https-encrypted'" class="subtle">Зашифруйте JSON с device_id, data и device_token с общим ключом AES-256-GCM. Токен устройства должен находиться внутри зашифрованного JSON. В API отправляется Base64-пакет в поле payload.</p><p v-else class="subtle">Отправляйте JSON с ID устройства и объектом data, а токен устройства — в заголовке Authorization: Bearer. Задайте IOT_DEVICE_TOKEN в окружении. Адаптер зашифрует данные и передаст их в Core.</p><details v-if="activeDevice.api_protocol !== 'https-encrypted'" class="payload-preview"><summary>Подключение с того же хоста</summary><p class="subtle">Локальный адрес адаптера <code>http://127.0.0.1:8081/telemetry</code>.</p></details></div><div class="code-heading"><span>Пример запроса</span><button type="button" class="text-button" @click="copyConnection"><Icon name="copy" :size="15" />Копировать</button></div><pre class="code-block">{{ connection.command }}</pre><template v-if="connection.plaintext"><div class="code-heading"><span>JSON до шифрования</span></div><pre class="code-block">{{ JSON.stringify(connection.plaintext, null, 2) }}</pre></template></section>
              <section class="terminal-panel"><div class="panel-header"><span>Схема данных</span></div><div class="panel-body"><h2>Принимаемые поля</h2><div v-if="activeDevice.telemetry_fields?.length" class="field-definitions"><div v-for="field in activeDevice.telemetry_fields" :key="field.name"><code>{{ field.name }}</code><span>{{ fieldTypes.find((t) => t.id === field.type)?.label }} {{ field.unit }}</span><small>{{ field.required === false ? 'Необязательное' : 'Обязательное' }}</small></div></div><p v-else class="form-intro">Схема свободная. Устройство может отправлять любые поля в объекте data.</p><button type="button" class="button secondary" @click="deviceEditor.open(activeDevice)">Изменить поля</button></div></section></div>
          </template>
          <template v-else><div class="section-heading"><div><h2>Правила устройства</h2><p class="subtle">{{ activeDevice.notifications_enabled ? 'Уведомления разрешены' : 'Уведомления отключены в настройках устройства' }}</p></div><button type="button" class="button primary" @click="showRule(activeDevice)">+ Создать правило</button></div><p v-if="ruleError" class="message error" role="alert">{{ ruleError }}</p><RuleList v-if="deviceRules.length" :rules="deviceRules" :devices="devices" :busy-id="ruleBusy" @edit="editRule" @toggle="mutateRule" @remove="mutateRule($event, true)" /><div v-else-if="!ruleError" class="empty-state"><h3>У этого устройства пока нет правил</h3><p>Выберите поле и условие, чтобы получать нужные уведомления.</p></div></template>
        </template><p v-else class="message">Устройство больше недоступно. Обновите список.</p>
      </template>
      <template v-else>
        <div :class="view === 'overview' ? 'overview-heading' : 'page-heading'">
          <h1>{{ title }}</h1>
          <button v-if="view === 'rules'" type="button" class="button primary" :disabled="loading && !devices.length" @click="showRule()">+ Создать правило</button>
          <button v-else-if="view !== 'telemetry'" type="button" class="button primary" @click="deviceEditor.open()">
            <Icon name="plus" :size="18" />Добавить устройство
          </button>
        </div>
        <div v-if="view === 'overview'" class="stats">
          <div class="stat"><span>Устройства</span><strong>{{ updatedAt ? devices.length : '—' }}<Icon name="devices" :size="22" /></strong></div>
          <div class="stat"><span>Активные правила</span><strong>{{ rulesReady ? activeRules : '—' }}<Icon name="rules" :size="22" /></strong></div>
        </div>
        <section v-if="view === 'overview' || view === 'devices'" :class="{ 'device-section': view === 'overview' }">
          <div class="section-heading">
            <h2 v-if="view === 'overview'">Устройства</h2>
            <div v-if="devices.length" class="tabs" aria-label="Фильтр устройств">
              <button v-for="option in filters" :key="option.id" type="button" :aria-pressed="filter === option.id" @click="filter = option.id">{{ option.label }}</button>
            </div>
            <button v-if="devices.length" type="button" class="text-button refresh-button" :disabled="loading" @click="refresh"><Icon name="refresh" :size="16" />Обновить</button>
          </div>
          <div v-if="visibleDevices.length" class="device-grid">
            <DeviceCard v-for="device in visibleDevices" :key="device.id" :device="device" @open="openDevice" />
          </div>
          <div v-else-if="loading && !updatedAt" class="empty-state compact" role="status">Загружаем устройства…</div>
          <div v-else-if="!syncError || updatedAt" class="empty-state">
            <h3>{{ devices.length ? 'Устройства не найдены' : 'Устройств пока нет' }}</h3>
            <p v-if="devices.length">Измените запрос или фильтр.</p>
          </div>
        </section>
        <section v-else-if="view === 'rules'" class="rules-section"><div class="rules-toolbar"><label class="field inline-field"><span>Устройство</span><select v-model="ruleDevice"><option value="all">Все устройства</option><option v-for="d in devices" :key="d.id" :value="d.id">{{ d.name }}</option></select></label><button type="button" class="text-button" :disabled="loading" @click="refresh"><Icon name="refresh" :size="16" />Обновить</button></div><p v-if="ruleError" class="message error" role="alert">{{ ruleError }}</p><RuleList v-if="filteredRules.length" :rules="filteredRules" :devices="devices" :busy-id="ruleBusy" show-device @edit="editRule" @toggle="mutateRule" @remove="mutateRule($event, true)" /><div v-else-if="loading && !rulesReady" class="empty-state compact" role="status">Загружаем правила…</div><div v-else-if="!ruleError" class="empty-state"><h3>{{ rules.length ? 'Правила не найдены' : 'Правил пока нет' }}</h3><p>{{ rules.length ? 'Измените фильтр устройства или поисковый запрос.' : devices.length ? 'Выберите устройство и задайте первое условие.' : 'Сначала подключите устройство, затем добавьте правило.' }}</p></div></section>
        <section v-else class="feed-section"><div class="section-heading"><h2>История измерений</h2><button type="button" class="text-button" :disabled="loading" @click="refresh"><Icon name="refresh" :size="16" />Обновить</button></div><ReadingTable v-if="readings.length" :readings="readings" show-device @open="openDevice" /><div v-else class="empty-state"><h3>Ожидаем данные</h3><p>{{ query ? 'По этому запросу измерений пока нет.' : 'История появится после первого измерения.' }}</p></div></section>
      </template>
    </div></main>
    <DeviceToken ref="deviceToken" />
    <DeviceEditor ref="deviceEditor" :token="token" :profile="profile" @saved="deviceSaved" @removed="deviceRemoved" @auth-error="handlePrivateError" /><RuleEditor ref="ruleEditor" :token="token" :devices="devices" @saved="ruleSaved" @auth-error="handlePrivateError" />
  </div>
  <div v-if="toast" class="toast" role="status"><Icon name="check" :size="18" />{{ toast }}<button type="button" class="icon-button" aria-label="Закрыть сообщение" @click="toast = ''"><Icon name="close" :size="16" /></button></div>
</template>
