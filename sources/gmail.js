const { ImapFlow } = require('imapflow');
const notify = require('../notify');

async function start() {
  if (process.env.GMAIL_ENABLED !== 'true') {
    console.log('Gmail alerts off (set GMAIL_ENABLED=true to enable)');
    return;
  }

  const user = process.env.GMAIL_USER;
  const pass = process.env.GMAIL_APP_PASSWORD;
  if (!user || !pass) { console.log('Gmail alerts off (GMAIL_USER / GMAIL_APP_PASSWORD not set)'); return; }

  const client = new ImapFlow({
    host: 'imap.gmail.com', port: 993, secure: true,
    auth: { user, pass }, logger: false,
  });
  client.on('error', (e) => console.error('Gmail error:', e.message));
  client.on('close', () => setTimeout(start, 30000));

  try {
    await client.connect();
    await client.mailboxOpen('INBOX');
    console.log('Gmail connected');
    client.on('exists', async (info) => {
      if (info.count <= info.prevCount) return;
      const lock = await client.getMailboxLock('INBOX');
      try {
        const msg = await client.fetchOne(String(info.count), { envelope: true });
        const from = msg.envelope.from?.[0];
        const name = from?.name || from?.address || 'Unknown';
        notify('gmail', `Mail ${name}: ${msg.envelope.subject || '(no subject)'}`);
      } catch (e) {
        console.error('Gmail fetch failed:', e.message);
      } finally { lock.release(); }
    });
  } catch (e) {
    console.error('Gmail connect failed:', e.message);
    setTimeout(start, 60000);
  }
}

module.exports = { start };
