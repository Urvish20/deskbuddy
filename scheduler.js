const cron = require('node-cron');
const db = require('./db');
const notify = require('./notify');

const TZ = process.env.TZ || 'Asia/Kolkata';
const tasks = new Map();

function register(row) {
  if (!row.cron || tasks.has(row.id)) return;
  tasks.set(row.id, cron.schedule(row.cron, () => notify('reminder', row.text), { timezone: TZ }));
}

function add({ text, cronExpr, runAt }) {
  const info = db.prepare('INSERT INTO schedules (text, cron, run_at) VALUES (?, ?, ?)')
    .run(text, cronExpr || null, runAt || null);
  const row = db.prepare('SELECT * FROM schedules WHERE id = ?').get(info.lastInsertRowid);
  register(row);
  return row;
}

function remove(id) {
  const t = tasks.get(id);
  if (t) { t.stop(); tasks.delete(id); }
  db.prepare('DELETE FROM schedules WHERE id = ?').run(id);
}

function start() {
  db.prepare('SELECT * FROM schedules WHERE cron IS NOT NULL').all().forEach(register);
  setInterval(() => {
    const due = db.prepare(
      'SELECT * FROM schedules WHERE done = 0 AND run_at IS NOT NULL AND run_at <= ?'
    ).all(new Date().toISOString());
    for (const row of due) {
      notify('reminder', row.text);
      db.prepare('UPDATE schedules SET done = 1 WHERE id = ?').run(row.id);
    }
  }, 30000);
}

module.exports = { add, remove, start, validate: cron.validate };
