const el = id => document.getElementById(id);

const icons = [
  '<path d="M2 12h4l3-7 4 14 3-8h6"/>',
  '<path d="M3 17h14a3 3 0 0 0 0-6H9a2 2 0 1 1 0-4h4M3 21h10"/>',
  '<path d="M5 21V3h13v18M3 21h18M14 12h1"/>',
  '<path d="M12 2c2 5-2 6 1 10 1-1 3-3 3-5 6 7 5 13-2 15-8 0-12-6-7-12 0 4 3 4 3 2 2-3 2-6 2-10Z"/>'
];

const MQTT_URL = 'wss://broker.hivemq.com:8884/mqtt';

const FRAME_TOPIC = 'felo_2006/camera/frame';
const TOPICS = [
  FRAME_TOPIC,
  'felo_2006/site/status/stm32',
  'felo_2006/site/status/bridge',
  'felo_2006/site/telemetry'
];

let latestTelemetry = null;
let stm32Status = null;
let bridgeStatus = null;
let gasHistory = [];
let activityEvents = [];
let mqttClient = null;

function setMqttStatus(label, connected) {
  const node = el('mqtt-status');
  if (!node) return;
  node.textContent = label;
  node.classList.toggle('connected', Boolean(connected));
  node.classList.toggle('disconnected', !connected);
  node.style.color = connected ? '#16834a' : '#b36b16';
}

function addEvent(source, message, timestamp) {
  const date = timestamp ? new Date(Number(timestamp) * 1000) : new Date();
  const time = Number.isNaN(date.getTime())
    ? new Date().toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' })
    : date.toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' });

  activityEvents.unshift({ time, source, message });
  activityEvents = activityEvents.slice(0, 40);
  renderActivity();
}

function renderActivity() {
  const rows = el('rows');
  if (!rows) return;
  const filter = el('filter')?.value || 'All sources';
  const visible = activityEvents.filter(event =>
    filter === 'All sources' || event.source === filter
  );

  rows.innerHTML = visible.length
    ? visible.map(event =>
        `<div class="row"><time>${event.time}</time><b>${escapeHtml(event.message)}</b><small>${escapeHtml(event.source)}</small></div>`
      ).join('')
    : '<div class="row"><small>No live events received yet.</small></div>';
}

function escapeHtml(value) {
  return String(value ?? '').replace(/[&<>"']/g, char => ({
    '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;'
  })[char]);
}

function renderSensors() {
  const t = latestTelemetry || {};
  const stm32Online = stm32Status?.online === true;
  const bridgeOnline = bridgeStatus?.online === true;
  const gas = Number.isFinite(Number(t.gas)) ? Number(t.gas) : null;
  const smoke = t.smoke === true;
  const flame = t.flame === true;
  const gasDanger = smoke || ['GAS_SMOKE_WARNING', 'ESCALATED_FIRE', 'URGENT_GAS_LEAK'].includes(t.state);
  const gasWord = gasDanger ? 'Danger' : t.adc_ok === 0 ? 'Sensor error' :
    t.ready === 0 ? 'Warming up' : gas === null ? 'Waiting' : 'Safe';
  const door = t.door || 'Unknown';
  const state = t.state || 'Waiting for telemetry';

  const cards = [
    {
      name: 'System state',
      value: state,
      detail: `STM32: ${stm32Online ? 'Online' : stm32Status ? 'Offline' : 'Waiting'} · Bridge: ${bridgeOnline ? 'Online' : bridgeStatus ? 'Offline' : 'Waiting'}`
    },
    {
      name: 'Smoke / gas',
      value: gasWord,
      detail: `MQ-2 · ready: ${t.ready ?? '—'} · ADC: ${t.adc_ok ?? '—'}`
    },
    {
      name: 'Access door',
      value: String(door).toUpperCase(),
      detail: `Door sensor · confirmed: ${t.confirmed ?? '—'}`
    },
    {
      name: 'Flame sensor',
      value: flame ? 'Danger' : t.flame === false ? 'Safe' : 'Waiting',
      detail: `PB15: ${t.PB15 ?? '—'} · priority: ${t.priority ?? '—'}`
    }
  ];

  el('sensors').innerHTML = cards.map((card, i) =>
    `<article class="sensor">
      <div class="sr"><span class="icon"><svg viewBox="0 0 24 24">${icons[i]}</svg></span>${card.name}</div>
      <div class="value">${escapeHtml(card.value)}</div>
      <small>${escapeHtml(card.detail)}</small>
    </article>`
  ).join('');

  if (gas !== null) {
    gasHistory.push(gas);
    gasHistory = gasHistory.slice(-24);
    el('chart').innerHTML = gasHistory.map(value =>
      `<i title="${value} ADC" style="height:${Math.max(3, Math.min(100, value / Math.max(250, ...gasHistory) * 100))}%"></i>`
    ).join('');
  }

  const risk = el('risk');
  if (risk) risk.textContent = smoke || flame ? 'Alert' : state;
  const gauge = el('gauge');
  if (gauge) {
    gauge.textContent = gasDanger || flame ? 'Danger' : gas === null ? '—' : gasWord === 'Safe' ? 'Safe' : '…';
    gauge.title = 'Gas and flame status';
    gauge.parentElement.style.cssText = smoke || flame
      ? 'background:#ffe0df;color:#a3211b'
      : '';
  }

  if (el('people')) el('people').textContent = '—';
  if (el('dwell')) el('dwell').textContent = '—';
}

function handleMessage(topic, payload) {
  if (topic.startsWith('felo_2006/site/recipients')) return;
  if (topic === FRAME_TOPIC) {
    displayFrame(payload);
    return;
  }
  let data;
  try {
    data = JSON.parse(payload.toString());
  } catch (error) {
    addEvent('Bridge', `Invalid JSON received on ${topic}`);
    return;
  }

  if (topic === 'felo_2006/site/status/stm32') {
    stm32Status = data;
    addEvent('STM32', `STM32 ${data.online ? 'online' : 'offline'}`);
  } else if (topic === 'felo_2006/site/status/bridge') {
    bridgeStatus = data;
    addEvent('Bridge', `Bridge ${data.online ? 'online' : 'offline'} · bad frames: ${data.bad_frames ?? 0} · queue drops: ${data.queue_drops ?? 0}`);
  } else if (topic === 'felo_2006/site/telemetry') {
    latestTelemetry = data;
    const parts = [
      `Gas ${['GAS_SMOKE_WARNING', 'ESCALATED_FIRE', 'URGENT_GAS_LEAK'].includes(data.state) || data.smoke ? 'DANGER' : data.ready === 0 ? 'warming up' : 'safe'}`,
      `smoke ${data.smoke ? 'YES' : 'no'}`,
      `flame ${data.flame ? 'YES' : 'no'}`,
      `door ${data.door ?? 'unknown'}`,
      `state ${data.state ?? 'unknown'}`
    ];
    addEvent('STM32', parts.join(' · '), data.timestamp);
  }

  renderSensors();
}

function connectMqtt() {
  if (!window.mqtt) {
    setMqttStatus('MQTT library unavailable', false);
    console.error('MQTT.js did not load. Check the internet connection or CDN script.');
    return;
  }

  setMqttStatus('Connecting to MQTT…', false);
  mqttClient = window.mqtt.connect(MQTT_URL, {
    clientId: `sitewatch_${Math.random().toString(16).slice(2, 10)}`,
    clean: true,
    connectTimeout: 10000,
    reconnectPeriod: 3000
  });

  mqttClient.on('connect', () => {
    setMqttStatus('MQTT connected', true);
    mqttClient.subscribe(TOPICS, { qos: 0 }, error => {
      if (error) {
        setMqttStatus('MQTT subscription failed', false);
        console.error('MQTT subscribe error:', error);
      }
    });
  });

  mqttClient.on('message', handleMessage);
  mqttClient.on('reconnect', () => setMqttStatus('Reconnecting…', false));
  mqttClient.on('close', () => setMqttStatus('MQTT disconnected', false));
  mqttClient.on('error', error => {
    setMqttStatus('MQTT connection error', false);
    console.error('MQTT error:', error);
  });
}

function theme(dark) {
  document.body.classList.toggle('dark', dark);
  el('theme').textContent = dark ? '☀' : '☾';
  el('theme').setAttribute('aria-pressed', dark);
}

theme(localStorage.theme ? localStorage.theme === 'dark' : matchMedia('(prefers-color-scheme:dark)').matches);
el('theme').onclick = () => {
  const dark = !document.body.classList.contains('dark');
  theme(dark);
  localStorage.theme = dark ? 'dark' : 'light';
};

el('expand').onclick = () => el('viewer').showModal();
el('close').onclick = () => el('viewer').close();
el('filter').onchange = renderActivity;

function nav() {
  document.querySelectorAll('nav a').forEach(a =>
    a.classList.toggle('active', a.hash === (location.hash || '#overview'))
  );
}
onhashchange = nav;
nav();

renderSensors();
renderActivity();

let frameUrl;
let expiryTimer;

function setCameraLive(live) {
  el('camera-status').textContent = live ? 'Live camera connected' : 'Waiting for camera frames';
  el('zone').textContent = live ? 'Live construction site feed' : 'Camera feed unavailable';
  el('camera-indicator').classList.toggle('green', live);
  el('camera-indicator').classList.toggle('red', !live);
  if (!live && frameUrl) {
    el('camera-stream').removeAttribute('src');
    el('viewer-stream').removeAttribute('src');
    URL.revokeObjectURL(frameUrl);
    frameUrl = null;
  }
}

function displayFrame(bytes) {
  if (bytes.length < 4 || bytes.length > 40000 || bytes[0] !== 255 || bytes[1] !== 216 ||
      bytes[bytes.length - 2] !== 255 || bytes[bytes.length - 1] !== 217) return;
  const previous = frameUrl;
  frameUrl = URL.createObjectURL(new Blob([bytes], {type: 'image/jpeg'}));
  el('camera-stream').src = frameUrl;
  el('viewer-stream').src = frameUrl;
  if (previous) URL.revokeObjectURL(previous);
  setCameraLive(true);
  clearTimeout(expiryTimer);
  expiryTimer = setTimeout(() => setCameraLive(false), 5000);
}

setCameraLive(false);
// connectMqtt() is called by auth.js after login
