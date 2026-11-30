export const protocols = [
  { id: 'http-json', label: 'HTTP / JSON', detail: 'Через HTTP-адаптер · порт 8081', path: '/telemetry' },
  { id: 'https-encrypted', label: 'HTTPS / AES-GCM', detail: 'Напрямую в Core · порт 8443', path: '/api/v1/telemetry' },
]
export const fieldTypes = [
  { id: 'number', label: 'Число' }, { id: 'string', label: 'Строка' },
  { id: 'boolean', label: 'Да / нет' }, { id: 'object', label: 'Объект' },
]
export const operators = [
  { id: 'gt', label: 'Больше', symbol: '>' }, { id: 'gte', label: 'Больше или равно', symbol: '>=' },
  { id: 'lt', label: 'Меньше', symbol: '<' }, { id: 'lte', label: 'Меньше или равно', symbol: '<=' },
  { id: 'eq', label: 'Равно', symbol: '==' }, { id: 'ne', label: 'Не равно', symbol: '!=' },
  { id: 'changed', label: 'Изменилось', symbol: 'changed' }, { id: 'delta', label: 'Изменение на', symbol: 'delta >=' },
]
export function protocolFor(device) {
  return protocols.find((p) => p.id === device?.api_protocol) || protocols[0]
}
export function sampleData(fields = []) {
  return Object.fromEntries(fields.map((field) => [field.name,
    ({ number: field.name === 'temperature' ? 22.5 : 42, string: 'value', boolean: true, object: {} })[field.type],
  ]))
}
export function publicDevice({ device_token, ...device }) {
  return device
}
export function ownsDevice(device, profile) {
  return profile?.id != null && device?.user_id != null && String(device.user_id) === String(profile.id)
}
export function connectionFor(device) {
  const protocol = protocolFor(device)
  const url = new URL(window.location.origin)
  url.protocol = protocol.id === 'http-json' ? 'http:' : 'https:'
  url.port = protocol.id === 'http-json' ? '8081' : '8443'
  url.pathname = protocol.path
  const body = protocol.id === 'http-json'
    ? { device_id: device.id, data: sampleData(device.telemetry_fields) }
    : { payload: '<AES-256-GCM: base64>' }
  const plaintext = protocol.id === 'https-encrypted'
    ? { device_id: device.id, data: sampleData(device.telemetry_fields), device_token: '<IOT_DEVICE_TOKEN>' }
    : null
  const headers = [
    ...(protocol.id === 'http-json' ? ['-H "Authorization: Bearer $IOT_DEVICE_TOKEN"'] : []),
    "-H 'Content-Type: application/json'",
  ]
  const command = [`curl '${url}'`, ...headers, `-d '${JSON.stringify(body)}'`].join(' \\\n  ')
  return { url: url.toString(), body, plaintext, command }
}
export function ruleCondition(rule) {
  const operator = operators.find((op) => op.id === rule.operator)
  return `${rule.field} ${operator?.symbol || rule.operator}${rule.operator === 'changed' ? '' : ` ${rule.threshold}`}`
}
export function knownFields(device) {
  const fields = new Map((device?.telemetry_fields || []).map((f) => [f.name, f]))
  for (const reading of device?.telemetry || []) {
    for (const [name, value] of Object.entries(reading.data || {})) {
      if (!fields.has(name)) fields.set(name, { name, type: typeof value, unit: '' })
    }
  }
  return [...fields.values()]
}

export function appearanceFor(device) {
  const fields = knownFields(device).map((field) => field.name.toLowerCase())
  const name = (device?.name || '').toLocaleLowerCase('ru')
  const kinds = [
    { icon: 'camera', label: 'Камера', fields: /^(image|frame|snapshot|video)$/, name: /камер|camera|webcam/ },
    { icon: 'door', label: 'Датчик открытия', fields: /^(door|contact|opened|door_open)$/, name: /двер|открыти|door|contact/ },
    { icon: 'motion', label: 'Датчик движения', fields: /^(motion|presence|pir|occupancy)$/, name: /движени|присутств|motion|presence/ },
    { icon: 'thermometer', label: 'Датчик температуры', fields: /^(temperature|temp|temp_c|temp_f)$/, name: /температур|термометр|temperature|thermo/ },
    { icon: 'droplet', label: 'Датчик влажности', fields: /^(humidity|moisture|soil_moisture|water_level)$/, name: /влажност|воды|протеч|humidity|moisture|water/ },
    { icon: 'bulb', label: 'Датчик освещения', fields: /^(light|lux|illuminance|brightness)$/, name: /свет|освещ|ламп|light|lamp/ },
    { icon: 'battery', label: 'Батарея', fields: /^(battery|battery_level|charge|soc)$/, name: /батаре|аккумулятор|battery/ },
    { icon: 'bolt', label: 'Датчик питания', fields: /^(voltage|current|power|watts|energy)$/, name: /напряжени|питани|энерги|voltage|power|energy/ },
    { icon: 'gauge', label: 'Датчик давления', fields: /^(pressure|barometer)$/, name: /давлени|барометр|pressure/ },
  ]
  return kinds.find((kind) => fields.some((field) => kind.fields.test(field))) ||
    kinds.find((kind) => kind.name.test(name)) ||
    { icon: 'chip', label: 'IoT-устройство' }
}
