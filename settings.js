const db = require('./db');

function get(key, fallback = null) {
  const row = db.prepare('SELECT value FROM settings WHERE key = ?').get(key);
  return row ? row.value : fallback;
}

function set(key, value) {
  db.prepare('INSERT INTO settings (key, value) VALUES (?, ?) ON CONFLICT(key) DO UPDATE SET value = excluded.value')
    .run(key, String(value));
}

function all(prefix) {
  return db.prepare('SELECT key, value FROM settings WHERE key LIKE ?').all(prefix + '%').map((r) => [r.key, r.value]);
}

module.exports = { get, set, all };
