const db = require('./db');
const settings = require('./settings');
const { bus, send, clean } = require('./device');

// Do Not Disturb keeps messages in the history but does not show them on the desk.
// Uptime alerts still go through.
function notify(source, text) {
  const t = clean(text);
  if (!t) return;
  db.prepare('INSERT INTO notifications (source, text) VALUES (?, ?)').run(source, t);
  const held = settings.get('dnd') === '1' && source !== 'uptime';
  if (!held) send('msg', t);
  bus.emit('notification', { source, text: t, held, created_at: new Date().toISOString() });
}

module.exports = notify;
