<script setup>
import { computed, getCurrentInstance, onActivated, onDeactivated, onMounted, onUnmounted, ref } from 'vue'
import { apiFetch } from '../../fetch_utils'

const model = ref(null)
const status = ref({})
const busy = ref(false)
const message = ref('')
const failed = ref(false)
const showRecords = ref(false)
let timer

/** @brief An upstream router can change its public IP without a Windows notification. */
const adapterOnly = computed(() => {
  const groups = model.value?.config.dnsconf || []
  return groups.length > 0 && groups.every(group => [group.ipv4, group.ipv6].every(ip => !ip.enable || ip.gettype === 'netInterface'))
})
const eventMode = computed(() => adapterOnly.value && model.value.config.on_change)
const stateLabel = computed(() => {
  const s = status.value
  if (s.unavailable) return 'statusError'
  if (!s.enabled) return 'disabled'
  if (s.retrying) return 'retryScheduled'
  if (s.on_change) return s.running ? 'checkingNow' : 'watching'
  return s.running ? 'running' : 'stopped'
})

/** @brief Preserve upstream names where the current locale has no provider-specific label. */
const i18n = getCurrentInstance().proxy
function localLabel(section, key, fallback = key) {
  const path = 'config.ddns.' + section + '.' + key
  return i18n.$te?.(path) ? i18n.$t(path) : fallback
}

/** @brief Build an independent record set using the upstream address-family keys. */
function addProfile() {
  const ip = family => ({
    enable: family === 'ipv4', gettype: 'url', url: model.value.sources[family][0],
    netinterface: '', ipv6reg: '', domains: [],
  })
  model.value.config.dnsconf.push({
    name: '', ttl: 600, httpinterface: '',
    dns: { name: 'alidns', id: '', secret: '', extparam: '' },
    ipv4: ip('ipv4'), ipv6: ip('ipv6'),
  })
}

/** @brief Never reuse one provider's credentials with another. */
function changeProvider(group) {
  delete group.slot
  group.dns = { name: group.dns.name, id: '', secret: '', extparam: '' }
}

/** @brief Keep the editor independent of the general Sunshine configuration form. */
async function run(action, payload) {
  if (busy.value) return
  busy.value = true
  message.value = ''
  failed.value = false
  showRecords.value = false
  try {
    const response = await apiFetch('./api/ddns/' + action, payload ? {
      method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(payload),
    } : {})
    if (!response.ok) throw new Error()
    const data = await response.json()
    status.value = data
    if (action === 'check') {
      showRecords.value = true
    } else if (action === 'config') {
      model.value = data
      if (payload) message.value = 'saved'
    } else {
      message.value = data.on_change ? '' : 'updated'
    }
  } catch {
    failed.value = true
    message.value = 'error'
  } finally {
    busy.value = false
  }
}

/** @brief Poll only while the settings page is visible, preserving unsaved edits. */
function watchStatus() {
  clearInterval(timer)
  timer = setInterval(async () => {
    if (!model.value || busy.value || document.hidden) return
    const before = status.value
    try {
      const response = await apiFetch('./api/ddns/status')
      if (!response.ok) throw new Error()
      const next = await response.json()
      if (before === status.value && !busy.value) status.value = next
    } catch {
      if (before === status.value) status.value = { ...before, unavailable: true }
    }
  }, 5000)
}

onMounted(() => { run('config'); watchStatus() })
onActivated(watchStatus)
onDeactivated(() => clearInterval(timer))
onUnmounted(() => clearInterval(timer))
</script>

<template>
  <div id="ddns" class="config-page">
    <div class="d-flex flex-wrap align-items-center gap-2 mb-3">
      <h2 class="h4 mb-0">DDNS Go</h2>
      <span v-if="status.version" class="text-body-secondary">v{{ status.version }}</span>
      <span v-if="model" class="badge rounded-pill" :class="status.retrying ? 'text-bg-warning' : ['running','watching','checkingNow'].includes(stateLabel) ? 'text-bg-success' : 'text-bg-secondary'">
        {{ $t('config.ddns.' + stateLabel) }}
      </span>
    </div>
    <p v-if="status.on_change && status.enabled && status.outcome && !status.running" role="status" class="form-text">
      {{ $t('config.ddns.' + status.outcome) }}
    </p>
    <template v-if="!model">
      <span v-if="busy">{{ $t('config.ddns.loading') }}</span>
      <button v-else class="btn btn-outline-primary" @click="run('config')">{{ $t('config.ddns.retry') }}</button>
    </template>
    <form v-else @submit.prevent="run('config', model.config)">
      <fieldset :disabled="busy">
        <div v-if="eventMode && !status.onceInstalled" class="alert alert-warning">{{ $t('config.ddns.watchFailed') }}</div>
        <div v-if="!eventMode && !status.installed" class="alert alert-warning">{{ $t('config.ddns.missing') }}</div>
        <div class="form-check form-switch">
          <input id="ddns-enable" v-model="model.config.enabled" type="checkbox" class="form-check-input"
                 @change="model.config.enabled && !model.config.dnsconf.length && addProfile()">
          <label for="ddns-enable" class="form-check-label">{{ $t('config.ddns.enable') }}</label>
        </div>
        <p class="form-text">{{ $t('config.ddns.hint') }}</p>
        <div class="form-check form-switch">
          <input id="ddns-on-change" type="checkbox" class="form-check-input" aria-describedby="ddns-change-help"
                 :checked="eventMode" :disabled="!adapterOnly"
                 @change="model.config.on_change = $event.target.checked">
          <label for="ddns-on-change" class="form-check-label">{{ $t('config.ddns.onChange') }}</label>
          <p id="ddns-change-help" class="form-text">{{ $t('config.ddns.onChangeHint') }}</p>
        </div>
        <div v-for="(group, index) in model.config.dnsconf" :key="index" class="border rounded-3 p-3 mb-3">
          <div class="d-flex justify-content-between align-items-center mb-2">
            <h3 class="h6 mb-0">{{ group.name || $t('config.ddns.profile') + ' ' + (index + 1) }}</h3>
            <button type="button" class="btn btn-sm btn-outline-danger" @click="model.config.dnsconf.splice(index, 1)">
              {{ $t('config.ddns.remove') }}
            </button>
          </div>
          <div class="fields">
            <label>{{ $t('config.ddns.name') }}<input v-model.trim="group.name" class="form-control" maxlength="80"></label>
            <label>{{ $t('config.ddns.provider') }}
              <select v-model="group.dns.name" class="form-select" @change="changeProvider(group)">
                <option v-for="(info, key) in model.providers" :key="key" :value="key">{{ localLabel('providers', key, info[0]) }}</option>
              </select>
            </label>
            <template v-for="(field, i) in ['id', 'secret']" :key="field">
              <label v-if="model.providers[group.dns.name][i+1]">{{ localLabel('fields', model.providers[group.dns.name][i+1]) }}
                <input v-model.trim="group.dns[field]" type="password" autocomplete="new-password" class="form-control"
                       :required="group.slot == null" :placeholder="group.slot != null ? $t('config.ddns.savedKey') : ''">
              </label>
            </template>
            <label v-if="group.dns.name === 'vercel'">{{ $t('config.ddns.team') }}
              <input v-model.trim="group.dns.extparam" class="form-control">
            </label>
          </div>
          <div v-for="family in ['ipv4','ipv6']" :key="family" class="border-top pt-3 mt-3">
            <div class="form-check form-switch">
              <input :id="family + index" v-model="group[family].enable" type="checkbox" class="form-check-input"
                     :required="!group.ipv4.enable && !group.ipv6.enable">
              <label :for="family + index" class="form-check-label">{{ family === 'ipv4' ? 'IPv4 · A' : 'IPv6 · AAAA' }}</label>
            </div>
            <template v-if="group[family].enable">
              <p v-if="family === 'ipv6'" class="form-text">{{ $t('config.ddns.ipv6hint') }}</p>
              <div class="fields mt-2">
                <label>{{ $t('config.ddns.source') }}
                  <select v-model="group[family].gettype" class="form-select">
                    <option value="url">{{ $t('config.ddns.public') }}</option>
                    <option value="netInterface">{{ $t('config.ddns.adapter') }}</option>
                  </select>
                </label>
                <label v-if="group[family].gettype === 'url'">{{ $t('config.ddns.url') }}
                  <select v-model="group[family].url" class="form-select" required>
                    <option v-for="url in model.sources[family]" :key="url">{{ url }}</option>
                  </select>
                </label>
                <label v-else>{{ $t('config.ddns.interface') }}
                  <input v-model.trim="group[family].netinterface" class="form-control" list="ddns-interfaces" required>
                </label>
              </div>
              <label v-if="family === 'ipv6' && group.ipv6.gettype === 'netInterface'" class="w-100 mt-2">
                {{ $t('config.ddns.filter') }}<input v-model.trim="group.ipv6.ipv6reg" class="form-control">
              </label>
              <label class="w-100 mt-2">{{ $t('config.ddns.domains') }}
                <textarea :value="group[family].domains.join('\n')" class="form-control" rows="2" required placeholder="game.example.com"
                          @change="group[family].domains = $event.target.value.split(/\s+/).filter(Boolean)"></textarea>
              </label>
            </template>
          </div>
          <div class="fields mt-3">
            <label>{{ $t('config.ddns.ttl') }}<input v-model.number="group.ttl" type="number" min="1" max="86400" class="form-control" required></label>
            <label>{{ $t('config.ddns.outbound') }}
              <input v-model.trim="group.httpinterface" class="form-control" list="ddns-interfaces" :placeholder="$t('config.ddns.default')">
            </label>
          </div>
        </div>
        <datalist id="ddns-interfaces"><option v-for="name in model.interfaces" :key="name" :value="name"></option></datalist>
        <button type="button" class="btn btn-outline-primary btn-sm" :disabled="model.config.dnsconf.length >= 16" @click="addProfile">
          + {{ $t('config.ddns.add') }}
        </button>
        <details class="my-3">
          <summary>{{ $t('config.ddns.advanced') }}</summary>
          <div class="fields mt-2">
            <label v-if="!eventMode">{{ $t('config.ddns.interval') }}<input v-model.number="model.config.interval" type="number" min="30" max="86400" class="form-control" required></label>
            <label v-if="!eventMode">{{ $t('config.ddns.cache') }}<input v-model.number="model.config.cache" type="number" min="0" max="1000" class="form-control" required></label>
            <label>{{ $t('config.ddns.resolver') }}<input v-model.trim="model.config.resolver" class="form-control" :placeholder="$t('config.ddns.default')"></label>
          </div>
        </details>
        <button class="btn btn-primary" :disabled="model.config.enabled && (!(eventMode ? status.onceInstalled : status.installed) || !model.config.dnsconf.length)">
          {{ $t('config.ddns.apply') }}
        </button>
      </fieldset>
    </form>
    <p v-if="message" role="status" class="mt-3 alert" :class="failed ? 'alert-danger' : 'alert-success'">{{ $t('config.ddns.' + message) }}</p>
    <section v-if="model" class="mt-4 border-top pt-3">
      <div class="d-flex gap-2 flex-wrap">
        <button class="btn btn-outline-secondary" :disabled="busy || !status.enabled || (status.on_change && status.running)" @click="run('update', {})">{{ $t('config.ddns.update') }}</button>
        <button class="btn btn-outline-secondary" :disabled="busy || status.checking" @click="run('check', {})">
          {{ $t(status.checking ? 'config.ddns.loading' : 'config.ddns.check') }}
        </button>
      </div>
      <p class="form-text">{{ $t('config.ddns.notice') }} {{ $t('config.ddns.checkHint') }}</p>
      <div v-if="showRecords && status.records" class="text-break mb-3">
        <span v-if="!status.records.length">{{ $t('config.ddns.empty') }}</span>
        <div v-for="(record, i) in status.records" :key="i">
          {{ record.host }} · {{ record.family }} · {{ record.values.join(', ') || $t('config.ddns.empty') }}
        </div>
      </div>
      <details>
        <summary>{{ $t('config.ddns.logs') }}</summary>
        <p v-if="!status.events.length" class="form-text">{{ $t('config.ddns.noEvents') }}</p>
        <div v-for="(entry, i) in [...status.events].reverse()" :key="i">
          {{ new Date(entry.time * 1000).toLocaleString() }} · {{ $t('config.ddns.' + entry.event) }}
        </div>
      </details>
    </section>
  </div>
</template>

<style scoped>
.fields {
  display: grid;
  grid-template-columns: repeat(auto-fit, minmax(min(100%, 15rem), 1fr));
  gap: 0.85rem;
}
.fields label { min-width: 0; }
.fields input, .fields select, textarea { margin-top: 0.3rem; }
</style>
