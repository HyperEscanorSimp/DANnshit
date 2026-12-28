importScripts('page.js');

const DAN = 'http://127.0.0.1:47821/dan';
const enc = new TextEncoder();
const hex = (b) => Array.from(new Uint8Array(b), (x) => x.toString(16).padStart(2, '0')).join('');
const unhex = (s) => new Uint8Array((s.match(/../g) || []).map((h) => parseInt(h, 16)));
const nonce = () => hex(crypto.getRandomValues(new Uint8Array(16)));

async function mac(key, msg) {
  const k = await crypto.subtle.importKey('raw', key, {name: 'HMAC', hash: 'SHA-256'}, false, ['sign']);
  return hex(await crypto.subtle.sign('HMAC', k, enc.encode(msg)));
}

async function post(body, ms = 25000) {
  const r = await fetch(DAN, {
    method: 'POST', body: JSON.stringify(body), credentials: 'omit', redirect: 'error', cache: 'no-store',
    signal: AbortSignal.timeout(ms),
  });
  if (!r.ok) throw new Error(r.status === 403 ? 'denied' : 'DAN answered ' + r.status);
  return r.json();
}

async function secret() {
  const {key} = await chrome.storage.local.get('key');
  return key ? unhex(key) : null;
}

async function pair(code) {
  code = String(code).toUpperCase().replace(/[^A-Z0-9]/g, '');
  if (code.length !== 8) throw new Error('Enter the 8-character code DAN shows.');
  const c = enc.encode(code), n = nonce();
  let r;
  try {
    r = await post({op: 'pair', n, s: await mac(c, 'dan-pair|' + n)}, 5000);
  } catch (e) {
    throw new Error(e.message === 'denied' ? 'DAN did not accept that code.' : 'DAN is not running or not waiting to pair.');
  }
  if (typeof r.k !== 'string' || r.k.length !== 64 || r.s !== await mac(c, `dan-paired|${n}|${r.n}|${r.k}`))
    throw new Error('That is not your DAN.');
  const pad = unhex(await mac(c, `dan-key|${n}|${r.n}`)), k = unhex(r.k);
  for (let i = 0; i < 32; i++) k[i] ^= pad[i];
  await chrome.storage.local.set({key: hex(k)});
  loop();
}

async function call(key, msg) {
  const n = nonce(), t = Math.floor(Date.now() / 1000), b = JSON.stringify(msg);
  const r = await post({n, t, b, s: await mac(key, `dan-req|${n}|${t}|${b}`)});
  if (typeof r.b !== 'string' || r.s !== await mac(key, `dan-res|${n}|${r.b}`)) throw new Error('bad signature');
  return JSON.parse(r.b);
}

async function activeTab() {
  const w = await chrome.windows.getLastFocused({windowTypes: ['normal'], populate: true});
  const tab = w.tabs.find((t) => t.active);
  if (!tab || tab.incognito || !/^https?:\/\//.test(tab.url || '')) throw new Error('Open a web page in Brave first.');
  return tab;
}

async function inPage(tab, cmd) {
  const [res] = await chrome.scripting.executeScript({target: {tabId: tab.id}, func: danPage, args: [cmd]});
  if (!res || !res.result) throw new Error('Could not reach that page.');
  return res.result;
}

async function run(cmd) {
  try {
    const tab = await activeTab();
    if (cmd.op === 'read') return {...await inPage(tab, cmd), tab: tab.id};
    if (tab.id !== cmd.tab) return {error: 'The open tab changed, so nothing was done.'};
    if (cmd.op === 'back' || cmd.op === 'forward' || cmd.op === 'reload') {
      const check = await inPage(tab, {...cmd, op: 'check'});
      if (check.error) return check;
      if (cmd.op === 'back') await chrome.tabs.goBack(tab.id);
      else if (cmd.op === 'forward') await chrome.tabs.goForward(tab.id);
      else await chrome.tabs.reload(tab.id);
      return {done: true};
    }
    return await inPage(tab, cmd);
  } catch (e) {
    return {error: String(e.message || e).slice(0, 200)};
  }
}

let running = false, state = 'offline';

async function loop() {
  if (running) return;
  running = true;
  state = 'connecting';
  let result = null, misses = 0;
  while (true) {
    const key = await secret();
    if (!key) { state = 'unpaired'; break; }
    let r;
    try {
      r = await call(key, result ? {op: 'poll', result} : {op: 'poll', hello: state !== 'connected'});
      state = 'connected';
      result = null;
    } catch (e) {
      state = e.message === 'denied' ? 'denied' : 'offline';
      result = null;
      if (state === 'denied') break;
      await new Promise((r) => setTimeout(r, ++misses > 15 ? 4000 : 2000));
      continue;
    }
    misses = 0;
    if (r.cmd && typeof r.cmd.id === 'string') {
      result = {id: r.cmd.id, ...await run(r.cmd)};
      result.id = r.cmd.id;
    }
  }
  running = false;
}

chrome.runtime.onMessage.addListener((m, from, reply) => {
  if (from.id !== chrome.runtime.id || !String(from.url || '').startsWith(chrome.runtime.getURL(''))) return;
  (async () => {
    try {
      if (m.op === 'pair') { await pair(m.code); await new Promise((r) => setTimeout(r, 600)); }
      if (m.op === 'unpair') { await chrome.storage.local.remove('key'); state = 'unpaired'; }
      if (m.op === 'status') loop();
      const paired = !!(await secret());
      reply({paired, state: paired ? state : 'unpaired'});
    } catch (e) {
      reply({error: e.message});
    }
  })();
  return true;
});

chrome.storage.local.setAccessLevel({accessLevel: 'TRUSTED_CONTEXTS'});
chrome.alarms.create('dan', {periodInMinutes: 0.5});
chrome.alarms.onAlarm.addListener(loop);
chrome.runtime.onStartup.addListener(loop);
chrome.runtime.onInstalled.addListener(loop);
chrome.tabs.onActivated.addListener(loop);
chrome.tabs.onUpdated.addListener((id, c) => { if (c.status === 'complete') loop(); });
chrome.windows.onFocusChanged.addListener(loop);
loop();
