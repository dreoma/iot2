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
export function connectionFor(device) {
  const protocol = protocolFor(device)
  const url = new URL(window.location.origin)
  url.protocol = protocol.id === 'http-json' ? 'http:' : 'https:'
  url.port = protocol.id === 'http-json' ? '8081' : '8443'
  url.pathname = protocol.path
  const body = protocol.id === 'http-json'
    ? { device_id: device.id, data: sampleData(device.telemetry_fields) }
    : { payload: '<AES-256-GCM: base64>' }
  return { url: url.toString(), body, command: `curl '${url}' \\\n  -H 'Content-Type: application/json' \\\n  -d '${JSON.stringify(body)}'` }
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
