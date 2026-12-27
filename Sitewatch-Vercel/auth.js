(() => {
  const LOGIN_HASH = 'c60f7108505b74767e2a91f36f6936db6a0e7428352cf86ee11359080c846ad1'; // from make_key.py
  const TOPIC = 'felo_2006/site/recipients';
  const APPLIED = TOPIC + '/applied';
  const MAX = 5;
  const enc = new TextEncoder();
  const hex = buf => [...new Uint8Array(buf)].map(b => b.toString(16).padStart(2, '0')).join('');
  const EMAIL = /^[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}$/;
  let signKey, emails = [], version = 0;

  async function derive(password, salt) {
    const base = await crypto.subtle.importKey('raw', enc.encode(password), 'PBKDF2', false, ['deriveBits']);
    return hex(await crypto.subtle.deriveBits(
      { name: 'PBKDF2', hash: 'SHA-256', salt: enc.encode(salt), iterations: 200000 }, base, 256));
  }

  async function sign(text) {
    return hex(await crypto.subtle.sign('HMAC', signKey, enc.encode(text)));
  }

  const note = text => { el('mail-msg').textContent = text; };

  function render() {
    el('mail-list').replaceChildren(...emails.map(address => {
      const li = document.createElement('li');
      const remove = document.createElement('button');
      remove.textContent = 'Remove';
      remove.onclick = () => save(emails.filter(e => e !== address));
      li.append(address, remove);
      return li;
    }));
  }

  async function save(next) {
    if (!mqttClient?.connected) return note('Not connected to MQTT yet.');
    const ts = Math.max(Math.floor(Date.now() / 1000), version + 1);
    const body = `${ts}|${next.join(',')}`;
    const message = `${body}|${await sign('recipients|' + body)}`;
    mqttClient.publish(TOPIC, message, { qos: 1, retain: true }, error => {
      if (error) return note('Could not save.');
      version = ts; emails = next; render();
      note('Sent. Waiting for the ESP8266 to confirm...');
    });
  }

  async function receive(topic, payload) {
    const text = payload.toString();
    if (topic === APPLIED) {
      if (Number(text) === version) note('Saved on the ESP8266.');
      return;
    }
    if (topic !== TOPIC) return;
    const [ts, list, signature] = text.split('|');
    if (signature !== await sign(`recipients|${ts}|${list}`) || Number(ts) < version) return;
    version = Number(ts);
    emails = list ? list.split(',') : [];
    render();
  }

  async function open(keyHex) {
    const bytes = new Uint8Array(keyHex.match(/../g).map(h => parseInt(h, 16)));
    signKey = await crypto.subtle.importKey('raw', bytes, { name: 'HMAC', hash: 'SHA-256' }, false, ['sign']);
    document.body.classList.remove('locked');
    connectMqtt();
    if (!mqttClient) return;
    mqttClient.on('connect', () => mqttClient.subscribe([TOPIC, APPLIED], { qos: 1 }));
    mqttClient.on('message', receive);
  }

  async function login() {
    const user = el('login-user').value.trim().toLowerCase();
    const password = `${user}\n${el('login-pass').value}`;
    el('login-msg').textContent = 'Checking...';
    if (await derive(password, 'sitewatch-login') !== LOGIN_HASH) {
      el('login-msg').textContent = 'Wrong username or password.';
      return;
    }
    const keyHex = await derive(password, 'sitewatch-sign');
    sessionStorage.setItem('sw-key', keyHex);
    el('login-pass').value = el('login-msg').textContent = '';
    open(keyHex);
  }

  el('login-btn').onclick = login;
  el('login-user').onkeydown = el('login-pass').onkeydown = e => { if (e.key === 'Enter') login(); };
  el('logout').onclick = () => { sessionStorage.removeItem('sw-key'); location.reload(); };
  el('mail-add').onclick = () => {
    const address = el('mail-input').value.trim().toLowerCase();
    if (!EMAIL.test(address) || address.length > 64) return note('Enter a valid email.');
    if (emails.includes(address)) return note('Already added.');
    if (emails.length >= MAX) return note(`Up to ${MAX} extra addresses.`);
    el('mail-input').value = '';
    save([...emails, address]);
  };

  const saved = sessionStorage.getItem('sw-key');
  if (saved) open(saved);
})();
