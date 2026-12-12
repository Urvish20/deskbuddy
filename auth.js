const crypto = require('crypto');
const db = require('./db');

const SECRET = process.env.SESSION_SECRET || crypto.randomBytes(32).toString('hex');
if (!process.env.SESSION_SECRET) console.warn('SESSION_SECRET not set: logins reset on every restart');

const RANK = { viewer: 1, member: 2, admin: 3 };
const hashPw = (pw, salt) => crypto.scryptSync(pw, salt, 64).toString('hex');

function createUser(username, password, role = 'member') {
  const salt = crypto.randomBytes(16).toString('hex');
  db.prepare('INSERT INTO users (username, salt, hash, role) VALUES (?, ?, ?, ?)')
    .run(username, salt, hashPw(password, salt), role);
}

function verify(username, password) {
  const row = db.prepare('SELECT * FROM users WHERE username = ?').get(username);
  if (!row) return null;
  const a = Buffer.from(hashPw(password, row.salt), 'hex');
  const b = Buffer.from(row.hash, 'hex');
  return crypto.timingSafeEqual(a, b) ? row : null;
}

function sign(payload) {
  const body = Buffer.from(JSON.stringify(payload)).toString('base64url');
  const sig = crypto.createHmac('sha256', SECRET).update(body).digest('base64url');
  return body + '.' + sig;
}

function readToken(token) {
  if (!token) return null;
  const [body, sig] = token.split('.');
  if (!body || !sig) return null;
  const expected = crypto.createHmac('sha256', SECRET).update(body).digest('base64url');
  if (sig.length !== expected.length) return null;
  if (!crypto.timingSafeEqual(Buffer.from(sig), Buffer.from(expected))) return null;
  try {
    const p = JSON.parse(Buffer.from(body, 'base64url').toString());
    return p.exp > Date.now() ? p : null;
  } catch { return null; }
}

function cookieToken(req) {
  const raw = req.headers.cookie || '';
  const m = raw.split(';').map((s) => s.trim()).find((s) => s.startsWith('db_session='));
  return m ? m.slice('db_session='.length) : null;
}

function need(role) {
  return (req, res, next) => {
    const user = readToken(cookieToken(req));
    if (!user) return res.status(401).json({ error: 'login required' });
    if (RANK[user.role] < RANK[role]) return res.status(403).json({ error: 'not allowed for your role' });
    req.user = user;
    next();
  };
}

function seedAdmin() {
  const count = db.prepare('SELECT COUNT(*) c FROM users').get().c;
  if (count > 0) return;
  if (!process.env.ADMIN_USER || !process.env.ADMIN_PASS) {
    console.warn('No users exist. Set ADMIN_USER and ADMIN_PASS to create the first admin.');
    return;
  }
  createUser(process.env.ADMIN_USER, process.env.ADMIN_PASS, 'admin');
  console.log('Created admin user:', process.env.ADMIN_USER);
}

module.exports = { createUser, verify, sign, need, seedAdmin, RANK };
