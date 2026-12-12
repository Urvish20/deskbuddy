const db = require('../db');
const notify = require('../notify');
const { send } = require('../device');

async function checkAll() {
  const rows = db.prepare('SELECT * FROM monitors').all();
  for (const m of rows) {
    let up = 0;
    try {
      const r = await fetch(m.url, { signal: AbortSignal.timeout(10000), redirect: 'follow' });
      up = r.status < 500 ? 1 : 0;
    } catch { up = 0; }

    db.prepare('UPDATE monitors SET up = ?, checked_at = ? WHERE id = ?')
      .run(up, new Date().toISOString(), m.id);

    if (up !== m.up) {
      const host = new URL(m.url).hostname;
      notify('uptime', (up ? 'UP: ' : 'DOWN: ') + host);
      if (!up) { send('face', 'alert'); send('mode', 'face'); }
      else send('mode', 'clock');
    }
  }
}

function start() {
  setInterval(() => checkAll().catch((e) => console.error('uptime', e.message)), 120000);
}

module.exports = { start };
