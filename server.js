require('dotenv').config();
const express = require('express');
const crypto = require('crypto');
const path = require('path');
const db = require('./db');
const auth = require('./auth');
const notify = require('./notify');
const scheduler = require('./scheduler');
const settings = require('./settings');
const device = require('./device');
const { bus, state, send, clean } = device;

const { need } = auth;
const app = express();
app.set('trust proxy', 1);

// ---------- Desk connection (secured by DEVICE_KEY) ----------

function deviceAuth(req, res, next) {
  const key = String(req.headers['x-device-key'] || '');
  const want = process.env.DEVICE_KEY || '';
  if (!want || key.length !== want.length || !crypto.timingSafeEqual(Buffer.from(key), Buffer.from(want))) {
    return res.status(401).send('bad key');
  }
  next();
}

// Long poll: answers right away if there is news, otherwise waits up to 8 seconds.
app.get('/device/poll', deviceAuth, (req, res) => {
  const since = parseInt(req.query.since, 10) || 0;
  device.touch();
  const first = device.poll(since);
  if (first.lines.length || since <= 0 || since > first.latest) return res.type('text/plain').send(first.text);
  let done = false;
  const finish = () => {
    if (done) return;
    done = true;
    clearTimeout(timer);
    device.waiters.delete(finish);
    device.touch();
    res.type('text/plain').send(device.poll(since).text);
  };
  const timer = setTimeout(finish, 8000);
  device.waiters.add(finish);
  device.refresh();
  res.on('close', () => {
    if (done) return;
    done = true;
    clearTimeout(timer);
    device.waiters.delete(finish);
  });
});

app.post('/device/event', deviceAuth, express.text({ type: '*/*', limit: '1kb' }), (req, res) => {
  device.deviceEvent(req.body || '');
  res.send('ok');
});

// ---------- Webhooks (no login, secured by secret) ----------

app.post('/webhook/github', express.raw({ type: '*/*' }), (req, res) => {
  const secret = process.env.GITHUB_WEBHOOK_SECRET;
  if (!secret) return res.status(503).send('GITHUB_WEBHOOK_SECRET not set');
  const sig = req.headers['x-hub-signature-256'] || '';
  const expected = 'sha256=' + crypto.createHmac('sha256', secret).update(req.body).digest('hex');
  if (sig.length !== expected.length || !crypto.timingSafeEqual(Buffer.from(sig), Buffer.from(expected))) {
    return res.status(401).send('bad signature');
  }
  let p;
  try { p = JSON.parse(req.body.toString()); } catch { return res.status(400).send('bad json'); }
  const ev = req.headers['x-github-event'];
  const repo = p.repository?.name || 'repo';
  let text = null;
  if (ev === 'push') text = `GitHub ${repo}: ${p.commits?.length || 0} commit(s) by ${p.pusher?.name}`;
  else if (ev === 'issues' && p.action === 'opened') text = `Issue ${repo}: ${p.issue.title}`;
  else if (ev === 'pull_request' && ['opened', 'reopened'].includes(p.action)) text = `PR ${repo}: ${p.pull_request.title}`;
  else if (ev === 'issue_comment' && p.action === 'created') text = `Comment ${repo}: ${p.comment.body}`;
  else if (ev === 'workflow_run' && p.workflow_run?.conclusion === 'failure') text = `Build failed ${repo}`;
  if (text) notify('github', text);
  res.send('ok');
});

app.use(express.json({ limit: '50kb' }));

app.post('/webhook/generic', (req, res) => {
  if (!process.env.WEBHOOK_KEY || req.query.key !== process.env.WEBHOOK_KEY) return res.status(401).json({ error: 'bad key' });
  if (req.body?.label && req.body?.value) {
    pushStat(req.body.label, req.body.value, !!req.body.show);
    return res.json({ ok: true });
  }
  const text = req.body?.text;
  if (!text) return res.status(400).json({ error: 'text required' });
  notify(req.body.source || 'webhook', text);
  res.json({ ok: true });
});

function pushStat(label, value, show) {
  const l = clean(label).slice(0, 21);
  const v = clean(value).slice(0, 12);
  if (!l || !v) return false;
  send('stat', `${l}|${v}`, true);
  if (show) send('mode', 'stat');
  return true;
}

app.get('/healthz', (req, res) => res.send('ok'));

// ---------- Login ----------

const attempts = new Map();
app.post('/api/login', (req, res) => {
  const ip = req.ip;
  const a = attempts.get(ip) || { n: 0, t: Date.now() };
  if (Date.now() - a.t > 15 * 60 * 1000) { a.n = 0; a.t = Date.now(); }
  if (a.n >= 8) return res.status(429).json({ error: 'too many attempts, try later' });
  const user = auth.verify(String(req.body?.username || ''), String(req.body?.password || ''));
  if (!user) { a.n++; attempts.set(ip, a); return res.status(401).json({ error: 'wrong username or password' }); }
  attempts.delete(ip);
  const token = auth.sign({ u: user.username, role: user.role, exp: Date.now() + 7 * 24 * 3600 * 1000 });
  const secure = process.env.NODE_ENV === 'production' ? '; Secure' : '';
  res.setHeader('Set-Cookie', `db_session=${token}; HttpOnly; SameSite=Strict; Path=/; Max-Age=${7 * 24 * 3600}${secure}`);
  res.json({ username: user.username, role: user.role });
});

app.post('/api/logout', (req, res) => {
  res.setHeader('Set-Cookie', 'db_session=; HttpOnly; SameSite=Strict; Path=/; Max-Age=0');
  res.json({ ok: true });
});

app.get('/api/me', need('viewer'), (req, res) => res.json({ username: req.user.u, role: req.user.role, online: state.online, dnd: settings.get('dnd') === '1' }));

// ---------- Device control (member+) ----------

const FACES = ['happy', 'love', 'cool', 'wink', 'surprised', 'sleepy', 'busy', 'sad', 'angry', 'alert', 'auto'];
const EFFECTS = { typewriter: 60, scroll: 25, wave: 40, words: 50 };
const NAV_DIRS = ['straight', 'slight_right', 'right', 'sharp_right', 'uturn', 'sharp_left', 'left', 'slight_left', 'arrive'];


app.post('/api/send', need('member'), (req, res) => {
  const text = clean(req.body?.text || '');
  if (!text) return res.status(400).json({ error: 'text required' });
  notify('web:' + req.user.u, text);
  res.json({ ok: true });
});

app.post('/api/mode', need('member'), (req, res) => {
  const m = req.body?.mode;
  if (!['clock', 'weather', 'face', 'inbox', 'stat'].includes(m)) return res.status(400).json({ error: 'bad mode' });
  send('mode', m);
  res.json({ ok: true });
});

app.post('/api/face', need('member'), (req, res) => {
  const f = req.body?.name;
  if (!FACES.includes(f)) return res.status(400).json({ error: 'bad face' });
  send('face', f);
  send('mode', 'face');
  res.json({ ok: true });
});

app.post('/api/brightness', need('member'), (req, res) => {
  const v = Math.max(0, Math.min(255, parseInt(req.body?.value, 10) || 0));
  send('brightness', v);
  res.json({ ok: true });
});

app.get('/api/faces', need('viewer'), (req, res) => res.json({ faces: FACES, effects: Object.keys(EFFECTS) }));

app.post('/api/anim', need('member'), (req, res) => {
  const effect = req.body?.effect;
  const text = clean(req.body?.text || '');
  if (!EFFECTS[effect]) return res.status(400).json({ error: 'bad effect' });
  if (!text) return res.status(400).json({ error: 'text required' });
  const speed = Math.max(10, Math.min(500, parseInt(req.body?.speed, 10) || EFFECTS[effect]));
  send('anim', `${effect}|${speed}|${text}`);
  res.json({ ok: true });
});

app.post('/api/nav', need('member'), (req, res) => {
  const dir = req.body?.dir;
  if (!NAV_DIRS.includes(dir)) return res.status(400).json({ error: 'bad direction' });
  const dist = clean(req.body?.dist || '').slice(0, 7);
  const street = clean(req.body?.street || '').slice(0, 21);
  send('nav', `${dir}|${dist}|${street}`);
  res.json({ ok: true });
});

app.post('/api/nav/stop', need('member'), (req, res) => { send('nav', 'end'); res.json({ ok: true }); });

app.post('/api/stat', need('member'), (req, res) => {
  if (!pushStat(req.body?.label || '', req.body?.value || '', req.body?.show !== false)) {
    return res.status(400).json({ error: 'label and value required' });
  }
  res.json({ ok: true });
});

// 128x64 one-bit image, packed 16 bytes per row, least significant bit first (XBM), sent as base64.
app.post('/api/bitmap', need('member'), (req, res) => {
  const buf = Buffer.from(String(req.body?.data || ''), 'base64');
  if (buf.length !== 1024) return res.status(400).json({ error: 'bitmap must be 1024 bytes' });
  send('bitmap', buf);
  res.json({ ok: true });
});

app.post('/api/dnd', need('member'), (req, res) => {
  const on = !!req.body?.on;
  settings.set('dnd', on ? '1' : '0');
  if (on) { send('face', 'busy'); send('mode', 'face'); } else { send('mode', 'clock'); }
  res.json({ dnd: on });
});

app.post('/api/clear', need('member'), (req, res) => { send('clear', 1); res.json({ ok: true }); });

// ---------- Pomodoro ----------

app.post('/api/pomodoro/start', need('member'), (req, res) => {
  const minutes = Math.max(1, Math.min(180, parseInt(req.body?.minutes, 10) || 25));
  db.prepare('INSERT INTO pomodoro (minutes) VALUES (?)').run(minutes);
  send('timer', minutes * 60);
  bus.emit('pomodoro');
  res.json({ ok: true });
});

app.post('/api/pomodoro/stop', need('member'), (req, res) => { send('timer', 0); res.json({ ok: true }); });

app.get('/api/pomodoro/stats', need('viewer'), (req, res) => {
  const days = db.prepare(`
    SELECT date(started_at, '+330 minutes') AS day, COUNT(*) AS sessions, SUM(minutes) AS minutes
    FROM pomodoro WHERE completed = 1 AND started_at >= datetime('now', '-7 days')
    GROUP BY day ORDER BY day`).all();
  const today = db.prepare(`
    SELECT COUNT(*) AS sessions, COALESCE(SUM(minutes), 0) AS minutes
    FROM pomodoro WHERE completed = 1 AND date(started_at, '+330 minutes') = date('now', '+330 minutes')`).get();
  res.json({ today, days });
});

// ---------- Schedules (admin) ----------

app.get('/api/schedules', need('viewer'), (req, res) =>
  res.json(db.prepare('SELECT * FROM schedules WHERE done = 0 ORDER BY id DESC').all()));

app.post('/api/schedules', need('admin'), (req, res) => {
  const text = clean(req.body?.text || '');
  const { cron: cronExpr, runAt } = req.body || {};
  if (!text) return res.status(400).json({ error: 'text required' });
  if (cronExpr) {
    if (!scheduler.validate(cronExpr)) return res.status(400).json({ error: 'bad cron' });
  } else if (!runAt || isNaN(Date.parse(runAt)) || Date.parse(runAt) < Date.now()) {
    return res.status(400).json({ error: 'pick a future time' });
  }
  res.json(scheduler.add({ text, cronExpr, runAt: runAt ? new Date(runAt).toISOString() : null }));
});

app.delete('/api/schedules/:id', need('admin'), (req, res) => { scheduler.remove(+req.params.id); res.json({ ok: true }); });

// ---------- Uptime monitors (admin) ----------

app.get('/api/monitors', need('viewer'), (req, res) => res.json(db.prepare('SELECT * FROM monitors ORDER BY id').all()));

app.post('/api/monitors', need('admin'), (req, res) => {
  let url;
  try { url = new URL(req.body?.url).toString(); if (!/^https?:/.test(url)) throw 0; }
  catch { return res.status(400).json({ error: 'enter a full http(s) URL' }); }
  try { db.prepare('INSERT INTO monitors (url) VALUES (?)').run(url); }
  catch { return res.status(409).json({ error: 'already monitored' }); }
  res.json({ ok: true });
});

app.delete('/api/monitors/:id', need('admin'), (req, res) => {
  db.prepare('DELETE FROM monitors WHERE id = ?').run(+req.params.id);
  res.json({ ok: true });
});

// ---------- History ----------

app.get('/api/notifications', need('viewer'), (req, res) => {
  const limit = Math.min(200, parseInt(req.query.limit, 10) || 50);
  res.json(db.prepare('SELECT * FROM notifications ORDER BY id DESC LIMIT ?').all(limit));
});

app.delete('/api/notifications', need('admin'), (req, res) => { db.prepare('DELETE FROM notifications').run(); res.json({ ok: true }); });

// ---------- Users (admin) ----------

app.get('/api/users', need('admin'), (req, res) => res.json(db.prepare('SELECT id, username, role FROM users ORDER BY id').all()));

app.post('/api/users', need('admin'), (req, res) => {
  const { username, password, role } = req.body || {};
  if (!username || !password || password.length < 8) return res.status(400).json({ error: 'username and 8+ char password required' });
  if (!auth.RANK[role]) return res.status(400).json({ error: 'bad role' });
  try { auth.createUser(String(username), String(password), role); }
  catch { return res.status(409).json({ error: 'username taken' }); }
  res.json({ ok: true });
});

app.delete('/api/users/:id', need('admin'), (req, res) => {
  const me = db.prepare('SELECT id FROM users WHERE username = ?').get(req.user.u);
  if (me && me.id === +req.params.id) return res.status(400).json({ error: 'cannot delete yourself' });
  db.prepare('DELETE FROM users WHERE id = ?').run(+req.params.id);
  res.json({ ok: true });
});

// ---------- Live updates ----------

app.get('/api/stream', need('viewer'), (req, res) => {
  res.set({ 'Content-Type': 'text/event-stream', 'Cache-Control': 'no-cache', Connection: 'keep-alive' });
  res.flushHeaders();
  const push = (e, d) => res.write(`event: ${e}\ndata: ${JSON.stringify(d)}\n\n`);
  push('status', { ...state });
  const onStatus = (s) => push('status', s);
  const onNote = (n) => push('notification', n);
  const onPomo = () => push('pomodoro', {});
  bus.on('status', onStatus); bus.on('notification', onNote); bus.on('pomodoro', onPomo);
  const hb = setInterval(() => res.write(': hb\n\n'), 25000);
  req.on('close', () => {
    clearInterval(hb);
    bus.off('status', onStatus); bus.off('notification', onNote); bus.off('pomodoro', onPomo);
  });
});

// ---------- Events coming from the device ----------

bus.on('event', (v) => {
  if (v === 'timer_done') {
    db.prepare(`UPDATE pomodoro SET completed = 1 WHERE id = (
      SELECT id FROM pomodoro WHERE completed = 0 AND started_at >= datetime('now', '-4 hours')
      ORDER BY id DESC LIMIT 1)`).run();
    bus.emit('pomodoro');
  } else if (v.startsWith('pomodoro_start:')) {
    const mins = parseInt(v.split(':')[1], 10) || 25;
    db.prepare('INSERT INTO pomodoro (minutes) VALUES (?)').run(mins);
    bus.emit('pomodoro');
  }
});

app.use(express.static(path.join(__dirname, 'public')));

auth.seedAdmin();
scheduler.start();
require('./sources/gmail').start();
require('./sources/uptime').start();
require('./sources/weather').start();

const port = process.env.PORT || 3000;
app.listen(port, () => console.log('DeskBuddy server on port', port));
