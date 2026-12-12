const EventEmitter = require('events');
const settings = require('./settings');

// The desk talks to this server over HTTPS (long polling). No MQTT broker needed.
const bus = new EventEmitter();
const state = { online: false };

const queue = [];            // recent commands for the desk: { id, topic, value }
let nextId = 1;
const waiters = new Set();   // open long-poll requests
const retained = new Map();  // last value per topic that a freshly started desk should get (weather, stat)
let lastSeen = 0;

for (const [k, v] of settings.all('retained:')) retained.set(k.slice('retained:'.length), v);

function send(sub, val, retain = false) {
  const value = (Buffer.isBuffer(val) ? val.toString('base64') : String(val)).replace(/[\t\r\n]/g, ' ');
  if (retain) { retained.set(sub, value); settings.set('retained:' + sub, value); }
  queue.push({ id: nextId++, topic: sub, value });
  if (queue.length > 100) queue.shift();
  for (const wake of [...waiters]) wake();
}

// since <= 0 (desk just booted) or ahead of us (server restarted): send the retained values and resync.
function poll(since) {
  const latest = nextId - 1;
  const lines = [];
  if (since <= 0 || since > latest) {
    for (const [t, v] of retained) lines.push(`0\t${t}\t${v}`);
  } else {
    for (const q of queue) if (q.id > since) lines.push(`${q.id}\t${q.topic}\t${q.value}`);
  }
  return { latest, lines, text: `latest:${latest}\n` + lines.join('\n') + (lines.length ? '\n' : '') };
}

function refresh() {
  const on = waiters.size > 0 || Date.now() - lastSeen < 12000;
  if (on !== state.online) { state.online = on; bus.emit('status', { ...state }); }
}
function touch() { lastSeen = Date.now(); refresh(); }
setInterval(refresh, 3000);

function deviceEvent(v) { touch(); bus.emit('event', String(v).slice(0, 60)); }

// The OLED font only supports printable ASCII, and the screen fits about 80 characters.
function clean(text) {
  return String(text).replace(/[^\x20-\x7E]/g, '').trim().slice(0, 80);
}

module.exports = { bus, state, send, clean, poll, waiters, touch, refresh, deviceEvent };
