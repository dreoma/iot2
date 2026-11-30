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
import AnimeCompanions from './components/AnimeCompanions.vue'
import ReadingTable from './components/ReadingTable.vue'
import Icon from './components/Icon.vue'

const nav = [
  { id: 'overview', label: 'Обзор', command: './overview', icon: 'grid' },
  { id: 'devices', label: 'Устройства', command: './devices', icon: 'devices' },
  { id: 'rules', label: 'Правила', command: './rules', icon: 'rules' },
  { id: 'telemetry', label: 'Телеметрия', command: './telemetry', icon: 'activity' },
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

const telemetryCount = computed(() => devices.value.filter((d) => d.telemetry?.length).length)
const activeRules = computed(() => rules.value.filter((r) => r.enabled).length)
const lastReading = computed(() => devices.value.map((d) => d.telemetry?.[0]?.received_at).filter((t) => Number.isFinite(timestamp(t))).sort((a, b) => timestamp(b) - timestamp(a))[0])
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
const initial = computed(() => profile.value?.mail?.[0]?.toUpperCase() || '_')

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
      if (!handlePrivateError(error, currentToken)) ruleError.value = 'Не удалось загрузить правила. ' + errorMessage(error)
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
      <a class="brand" href="/app/" @click.prevent="navigate('overview')"><span class="brand-mark"><Icon name="sparkles" :size="25" /></span><span>i/o <strong>studio</strong><span class="brand-cursor">✦</span></span></a></div>
    <div v-if="token" class="topbar-search"><label class="search"><Icon name="search" :size="18" /><input v-model="query" type="search" :placeholder="view === 'rules' ? 'Поиск правил и устройств' : 'Поиск устройств'" aria-label="Поиск" @input="selectedId = null" /><kbd>⌘ K</kbd></label></div>
    <span v-else class="topbar-version">YOUR LITTLE IOT UNIVERSE <span>✦ ANIME EDITION</span></span>
    <div v-if="token" class="topbar-account"><span class="account-name">{{ profile?.mail || 'Загрузка…' }}</span><span class="avatar" aria-hidden="true">{{ initial }}</span><button class="icon-button" type="button" aria-label="Выйти" title="Выйти" :disabled="logoutBusy" @click="logout"><Icon name="logout" :size="18" /></button></div>
  </header>
  <AuthPanel v-if="!token" @signed-in="signedIn" />
  <div v-else class="workspace">
    <button v-if="drawer" type="button" class="drawer-overlay" aria-label="Закрыть меню" @click="drawer = false"></button>
    <aside class="sidebar" :class="{ 'is-open': drawer }">
      <div><p class="rail-label">ТВОЯ ВСЕЛЕННАЯ</p><nav id="navigation" aria-label="Разделы"><button v-for="item in nav" :key="item.id" class="nav-item" type="button" :aria-current="view === item.id ? 'page' : undefined" @click="navigate(item.id)"><Icon :name="item.icon" :size="18" /><span>{{ item.label }}</span><span v-if="item.id === 'devices'" class="nav-count">{{ devices.length }}</span><span v-if="item.id === 'rules' && rulesReady" class="nav-count">{{ rules.length }}</span></button></nav>
        <div class="rail-note"><AnimeCompanions variant="rail" /><div class="rail-club-title">Твой маленький tech-клуб <span>✧</span></div><p>Большие идеи начинаются<br />с маленьких устройств.</p></div></div>
      <div class="sidebar-bottom"><div class="system-status"><span class="status-square" :class="{ connected: updatedAt && !syncError }"></span><span>{{ syncError ? 'Нет связи с API' : updatedAt ? 'API подключён' : 'Подключение к API' }}</span></div><p>Обновление каждые 15 сек.</p><div class="sidebar-account"><span class="avatar">{{ initial }}</span><div><strong>Личный кабинет</strong><small :title="profile?.mail">{{ profile?.mail }}</small></div></div></div>
    </aside>
    <main class="dashboard"><div class="content">
      <div class="breadcrumb"><span>I/O Studio</span><span>/</span><span>{{ title }}</span><template v-if="activeDevice"><span>/</span><strong>{{ activeDevice.name }}</strong></template><span class="breadcrumb-state">{{ loading ? 'Обновляем…' : syncError ? 'Нет связи' : updatedAt ? 'Всё актуально' : 'Подключаемся…' }}</span></div>
      <p v-if="accountError" class="message error" role="alert">{{ accountError }}</p>
      <div v-if="syncError" class="message error status-banner" role="alert"><span>{{ syncError }}</span><button class="text-button" type="button" @click="refresh">Повторить</button></div>
      <template v-if="selectedId !== null">
        <button type="button" class="text-button back-button" @click="selectedId = null">Все устройства</button>
        <template v-if="activeDevice">
          <div class="page-heading"><div><p class="eyebrow">DEVICE_{{ String(activeDevice.id).padStart(3, '0') }} / {{ protocolFor(activeDevice).label }}</p><div class="device-detail-identity"><DeviceGlyph :device="activeDevice" /><h1>{{ activeDevice.name }}<span class="heading-cursor">✧</span></h1></div><p>Ваши данные, подключение и правила устройства.</p></div><button type="button" class="button secondary" @click="deviceEditor.open(activeDevice)"><Icon name="settings" :size="17" />Настроить</button></div>
          <div class="tabs detail-tabs" aria-label="Разделы устройства"><button type="button" :aria-pressed="detailTab === 'monitor'" @click="detailTab = 'monitor'">Мониторинг</button><button type="button" :aria-pressed="detailTab === 'connection'" @click="detailTab = 'connection'">Подключение и поля</button><button type="button" :aria-pressed="detailTab === 'rules'" @click="detailTab = 'rules'">Правила <span class="tab-count">{{ deviceRules.length }}</span></button></div>
          <template v-if="detailTab === 'monitor'">
            <div class="section-heading"><h2>Последнее измерение</h2><span class="subtle">{{ displayDate(activeReading?.received_at) }}</span></div>
            <div v-if="metrics.length" class="metric-grid"><article v-for="metric in metrics" :key="metric.key" class="metric-card"><span class="mono-label">{{ metric.key }}</span><strong>{{ displayValue(metric.value) }}<small>{{ metric.unit }}</small></strong><span class="subtle">{{ fieldLabel(metric.key) }}</span></article></div>
            <div v-else class="empty-state compact"><Icon name="planet" :size="36" /><h3>Ожидаем сигнал</h3><p>Подключите устройство и отправьте первое измерение.</p><button type="button" class="button secondary" @click="detailTab = 'connection'">Как подключить</button></div>
            <section v-if="activeReading" class="detail-section"><div class="section-heading"><h2>История измерений</h2><span class="mono-label">LAST 30</span></div><ReadingTable :readings="activeDevice.telemetry.slice(0, 30)" /></section>
          </template>
          <template v-else-if="detailTab === 'connection'">
            <section class="terminal-panel credential-panel">
              <div class="panel-header"><span>Токен устройства</span><span class="mono-label">{{ activeDevice.credentials_configured ? 'Настроен' : 'Не настроен' }}</span></div>
              <div class="panel-body">
                <p class="form-intro">Для приёма данных нужен отдельный токен устройства. Новый токен заменяет предыдущий; отзыв останавливает приём данных.</p>
                <p v-if="activeDevice.api_protocol !== 'https-encrypted'" class="message">HTTP передаёт токен открытым текстом. Используйте адаптер на доверенном localhost; для сети нужен HTTPS-прокси или защищённый VPN.</p>
                <div v-if="ownsDevice(activeDevice, profile)" class="credential-actions">
                  <button type="button" class="button secondary" :disabled="credentialBusy !== null || logoutBusy" @click="mutateCredentials(activeDevice)">{{ credentialBusy === activeDevice.id ? 'Выполняем…' : 'Выпустить новый токен' }}</button>
                  <button type="button" class="button secondary" :disabled="credentialBusy !== null || logoutBusy || !activeDevice.credentials_configured" @click="mutateCredentials(activeDevice, true)">Отозвать токен</button>
                </div>
                <p v-else class="subtle">Управлять токеном может только владелец устройства.</p>
                <p v-if="credentialError" class="message error" role="alert">{{ credentialError }}</p>
              </div>
            </section>
            <div class="connection-grid"><section class="terminal-panel"><div class="panel-header"><span>Подключение</span><span class="mono-label">{{ protocolFor(activeDevice).label }}</span></div><div class="panel-body"><h2>Подключение устройства</h2><p class="form-intro">{{ protocolFor(activeDevice).detail }}</p><div class="endpoint-line"><span>POST</span><code>{{ connection.url }}</code></div><p v-if="activeDevice.api_protocol === 'https-encrypted'" class="subtle">Зашифруйте JSON с device_id, data и device_token с общим ключом AES-256-GCM. Токен устройства должен находиться внутри зашифрованного JSON. В API отправляется Base64-пакет в поле payload.</p><p v-else class="subtle">Отправляйте JSON с ID устройства и объектом data, а токен устройства — в заголовке Authorization: Bearer. Задайте IOT_DEVICE_TOKEN в окружении. Адаптер зашифрует данные и передаст их в Core.</p></div><div class="code-heading"><span>Пример запроса</span><button type="button" class="text-button" @click="copyConnection"><Icon name="copy" :size="15" />Копировать</button></div><pre class="code-block">{{ connection.command }}</pre><template v-if="connection.plaintext"><div class="code-heading"><span>JSON до шифрования</span></div><pre class="code-block">{{ JSON.stringify(connection.plaintext, null, 2) }}</pre></template></section>
              <section class="terminal-panel"><div class="panel-header"><span>Схема данных</span><span class="mono-label">{{ activeDevice.telemetry_fields?.length || 0 }} FIELDS</span></div><div class="panel-body"><h2>Принимаемые поля</h2><div v-if="activeDevice.telemetry_fields?.length" class="field-definitions"><div v-for="field in activeDevice.telemetry_fields" :key="field.name"><code>{{ field.name }}</code><span>{{ fieldTypes.find((t) => t.id === field.type)?.label }} {{ field.unit }}</span><small>{{ field.required === false ? 'Необязательное' : 'Обязательное' }}</small></div></div><p v-else class="form-intro">Схема свободная. Устройство может отправлять любые поля в объекте data.</p><button type="button" class="button secondary" @click="deviceEditor.open(activeDevice)">Изменить поля</button></div></section></div>
          </template>
          <template v-else><div class="section-heading"><div><h2>Правила устройства</h2><p class="subtle">{{ activeDevice.notifications_enabled ? 'Уведомления разрешены' : 'Уведомления отключены в настройках устройства' }}</p></div><button type="button" class="button primary" @click="showRule(activeDevice)">+ Создать правило</button></div><p v-if="ruleError" class="message error" role="alert">{{ ruleError }}</p><RuleList v-if="deviceRules.length" :rules="deviceRules" :devices="devices" :busy-id="ruleBusy" @edit="editRule" @toggle="mutateRule" @remove="mutateRule($event, true)" /><div v-else-if="!ruleError" class="empty-state"><AnimeCompanions variant="empty" /><h3>У этого устройства пока нет правил</h3><p>Выберите поле и условие, чтобы получать нужные уведомления.</p><button type="button" class="button primary" @click="showRule(activeDevice)">+ Первое правило</button></div></template>
        </template><p v-else class="message">Устройство больше недоступно. Обновите список.</p>
      </template>
      <template v-else>
        <div v-if="view === 'overview'" class="anime-hero"><div class="hero-copy"><p class="eyebrow"><Icon name="sparkles" :size="15" /> ТВОЯ IoT-ВСЕЛЕННАЯ</p><h1>Маленькие устройства.<br /><span>Большие возможности.</span></h1><p>Собери свою команду устройств, наблюдай за данными<br class="desktop-break" /> и доверь рутину умным правилам.</p><div class="hero-actions"><button type="button" class="button primary" @click="deviceEditor.open()"><Icon name="plus" :size="18" />Подключить устройство</button><span class="hero-note">Немного магии. Много технологий.</span></div></div><AnimeCompanions /><span class="hero-corner-star" aria-hidden="true">✧</span></div>
        <div v-else class="page-heading"><div><p class="eyebrow">{{ view === 'devices' ? 'ТВОЯ КОМАНДА' : view === 'rules' ? 'МАГИЯ АВТОМАТИЗАЦИИ' : 'ПУЛЬС УСТРОЙСТВ' }}</p><h1>{{ title }}<span class="heading-cursor">✧</span></h1><p>{{ view === 'devices' ? 'Все ваши устройства и их подключения.' : view === 'rules' ? 'Задавайте условия. Автоматизируйте реакцию.' : 'Поток измерений ваших устройств.' }}</p></div><button v-if="view === 'rules'" type="button" class="button primary" :disabled="loading && !devices.length" @click="showRule()">+ Создать правило</button><button v-else type="button" class="button primary" @click="deviceEditor.open()">+ Добавить устройство</button></div>
        <div v-if="view === 'overview'" class="stats"><div class="stat"><span class="mono-label">Твои устройства</span><strong>{{ updatedAt ? String(devices.length).padStart(2, '0') : '--' }}<Icon name="devices" :size="24" /></strong><span class="subtle">{{ telemetryCount }} передают данные</span></div><div class="stat"><span class="mono-label">Активные правила</span><strong>{{ rulesReady ? String(activeRules).padStart(2, '0') : '--' }}<Icon name="rules" :size="24" /></strong><span class="subtle">{{ rulesReady ? `${rules.length} правил создано` : 'Загрузка правил' }}</span></div><div class="stat"><span class="mono-label">Последний сигнал</span><strong class="time-stat">{{ lastReading ? displayDate(lastReading, false) : '--:--:--' }}<Icon name="activity" :size="24" /></strong><span class="subtle">{{ lastReading ? displayDate(lastReading) : 'Ожидание первого измерения' }}</span></div></div>
        <section v-if="view === 'overview' || view === 'devices'" class="device-section"><div class="section-heading"><div><p class="eyebrow">ТВОЯ КОМАНДА НА СВЯЗИ</p><h2>{{ view === 'overview' ? 'Ваши устройства' : 'Список устройств' }} <span class="section-count">{{ devices.length }}</span></h2></div><button type="button" class="text-button" :disabled="loading" @click="refresh"><Icon name="refresh" :size="16" />{{ loading ? 'Синхронизация…' : 'Обновить' }}</button></div>
          <div class="tabs filter-tabs" aria-label="Фильтр устройств"><button v-for="option in filters" :key="option.id" type="button" :aria-pressed="filter === option.id" @click="filter = option.id">{{ option.label }}</button><span class="filter-trailing">{{ visibleDevices.length }} результатов</span></div>
          <div v-if="visibleDevices.length" class="device-grid"><DeviceCard v-for="device in visibleDevices" :key="device.id" :device="device" :rule-count="rules.filter((r) => r.device_id === device.id).length" @open="openDevice" /><button v-if="!query && filter === 'all'" type="button" class="add-device-card" @click="deviceEditor.open()"><span class="add-device-symbol"><Icon name="plus" :size="27" /></span><strong>Новое устройство</strong><span>API, поля, подключение</span></button></div>
          <div v-else-if="loading && !updatedAt" class="empty-state compact" role="status">Загружаем твою команду…</div><div v-else-if="!syncError || updatedAt" class="empty-state"><AnimeCompanions variant="empty" /><h3>{{ devices.length ? 'Совпадений нет' : 'Ваш первый сигнал начинается здесь' }}</h3><p>{{ devices.length ? 'Попробуйте изменить поиск или фильтр.' : 'Добавьте устройство, укажите его поля и выберите API.' }}</p><button v-if="!devices.length" type="button" class="button primary" @click="deviceEditor.open()">+ Добавить устройство</button></div>
        </section>
        <section v-else-if="view === 'rules'" class="rules-section"><div class="rules-toolbar"><label class="field inline-field"><span>Устройство</span><select v-model="ruleDevice"><option value="all">Все устройства</option><option v-for="d in devices" :key="d.id" :value="d.id">{{ d.name }}</option></select></label><span class="subtle">{{ filteredRules.length }} правил · {{ activeRules }} включено</span><button type="button" class="text-button" :disabled="loading" @click="refresh"><Icon name="refresh" :size="16" />Обновить</button></div><p v-if="ruleError" class="message error" role="alert">{{ ruleError }}</p><RuleList v-if="filteredRules.length" :rules="filteredRules" :devices="devices" :busy-id="ruleBusy" show-device @edit="editRule" @toggle="mutateRule" @remove="mutateRule($event, true)" /><div v-else-if="loading && !rulesReady" class="empty-state compact" role="status">Загружаем правила…</div><div v-else-if="!ruleError" class="empty-state"><AnimeCompanions variant="empty" /><h3>{{ rules.length ? 'Правила не найдены' : 'Добавим немного магии?' }}</h3><p>{{ rules.length ? 'Измените фильтр устройства или поисковый запрос.' : devices.length ? 'Выберите устройство и задайте первое условие.' : 'Сначала подключите устройство, затем добавьте правило.' }}</p><button v-if="!rules.length" type="button" class="button primary" @click="showRule()">+ {{ devices.length ? 'Создать правило' : 'Добавить устройство' }}</button></div></section>
        <section v-else class="feed-section"><div class="section-heading"><h2>История измерений</h2><button type="button" class="text-button" :disabled="loading" @click="refresh"><Icon name="refresh" :size="16" />Обновить</button></div><ReadingTable v-if="readings.length" :readings="readings" show-device @open="openDevice" /><div v-else class="empty-state"><Icon name="planet" :size="45" /><h3>Ожидаем данные</h3><p>{{ query ? 'По этому запросу измерений пока нет.' : 'История появится после первого пакета от устройства.' }}</p></div></section>
      </template>
      <footer class="app-footer"><span><Icon name="heart" :size="14" /> Твоя маленькая IoT-вселенная</span><span>{{ updatedAt ? `Синхронизация ${displayDate(updatedAt, false)}` : 'Ожидание подключения' }}</span></footer>
    </div></main>
    <DeviceToken ref="deviceToken" />
    <DeviceEditor ref="deviceEditor" :token="token" @saved="deviceSaved" @auth-error="handlePrivateError" /><RuleEditor ref="ruleEditor" :token="token" :devices="devices" @saved="ruleSaved" @auth-error="handlePrivateError" />
  </div>
  <div v-if="toast" class="toast" role="status"><Icon name="check" :size="18" />{{ toast }}<button type="button" class="icon-button" aria-label="Закрыть сообщение" @click="toast = ''"><Icon name="close" :size="16" /></button></div>
</template>
