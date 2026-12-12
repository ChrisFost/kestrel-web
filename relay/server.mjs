// Kestrel link relay (Node 18+, no dependencies). Pairs two players by room code and
// forwards binary link-cable messages between them. Same rules as worker.js (see there):
// per-IP connection + wrong-code limits, seats kept for the first phone id, per-connection budgets.
//   node server.mjs [port]      ->  ws://host:port/room/CODE?role=host|join&id=<phone id>
// Behind a reverse proxy, set TRUST_PROXY=1 so the client address comes from X-Forwarded-For.
import http from 'node:http';
import crypto from 'node:crypto';

const PORT = +(process.argv[2] || process.env.PORT || 8787);
const rooms = new Map(); // code -> { host, join, seats: { host, join }, until }
const CONN_PER_MIN = 120, FAILS_PER_WINDOW = 30, FAIL_WINDOW = 10 * 60 * 1000, SEAT_KEEP = 30 * 60 * 1000;
const MAX_MSG = 256 * 1024, BURST_MSGS = 6000, MSGS_PER_S = 1500, BURST_BYTES = 48 << 20, BYTES_PER_S = 8 << 20;
const MAX_ROOMS = 5000;
const nets = new Map(); // ip -> { conn: [t], fail: [t] }
function net(ip) {
  const now = Date.now(); let c = nets.get(ip);
  if (!c) { c = { conn: [], fail: [] }; nets.set(ip, c); }
  c.conn = c.conn.filter((t) => now - t < 60000); c.fail = c.fail.filter((t) => now - t < FAIL_WINDOW);
  return c;
}
setInterval(() => {
  const now = Date.now();
  for (const [ip, c] of nets) if (!c.conn.some((t) => now - t < 60000) && !c.fail.some((t) => now - t < FAIL_WINDOW)) nets.delete(ip);
  for (const [code, r] of rooms) if (!r.host && !r.join && r.until < now) rooms.delete(code);
}, 60000).unref();
const cleanId = (s) => String(s || '').replace(/[^A-Za-z0-9_-]/g, '').slice(0, 40);

function frame(data, binary) {
  const payload = Buffer.isBuffer(data) ? data : Buffer.from(data);
  const len = payload.length;
  let head;
  if (len < 126) head = Buffer.from([binary ? 0x82 : 0x81, len]);
  else if (len < 65536) { head = Buffer.alloc(4); head[0] = binary ? 0x82 : 0x81; head[1] = 126; head.writeUInt16BE(len, 2); }
  else { head = Buffer.alloc(10); head[0] = binary ? 0x82 : 0x81; head[1] = 127; head.writeBigUInt64BE(BigInt(len), 2); }
  return Buffer.concat([head, payload]);
}

class Peer {
  constructor(sock) { this.sock = sock; this.buf = Buffer.alloc(0); this.onmsg = null; this.onclose = null; this.closed = false; }
  send(data, binary) { if (!this.closed) this.sock.write(frame(data, binary)); }
  feed(chunk) {
    this.buf = Buffer.concat([this.buf, chunk]);
    for (;;) {
      if (this.buf.length < 2) return;
      const op = this.buf[0] & 15, masked = this.buf[1] & 0x80;
      let len = this.buf[1] & 127, off = 2;
      if (len === 126) { if (this.buf.length < 4) return; len = this.buf.readUInt16BE(2); off = 4; }
      else if (len === 127) { if (this.buf.length < 10) return; len = Number(this.buf.readBigUInt64BE(2)); off = 10; }
      if (len > MAX_MSG) { this.close(); return; }
      const need = off + (masked ? 4 : 0) + len;
      if (this.buf.length < need) return;
      let data = this.buf.subarray(off + (masked ? 4 : 0), need);
      if (masked) { const m = this.buf.subarray(off, off + 4); data = Buffer.from(data.map((b, i) => b ^ m[i & 3])); }
      this.buf = this.buf.subarray(need);
      if (op === 8) { this.close(); return; }
      if (op === 9) { this.sock.write(Buffer.concat([Buffer.from([0x8A, data.length]), data])); continue; }
      if ((op === 1 || op === 2) && this.onmsg) this.onmsg(data, op === 2);
    }
  }
  close() { if (this.closed) return; this.closed = true; try { this.sock.end(Buffer.from([0x88, 0])); } catch {} if (this.onclose) this.onclose(); }
}

const server = http.createServer((req, res) => {
  res.writeHead(200, { 'content-type': 'text/plain', 'access-control-allow-origin': '*' });
  res.end('Kestrel link relay\n');
});
server.on('upgrade', (req, sock) => {
  const url = new URL(req.url, 'http://x');
  const m = url.pathname.match(/^\/room\/([A-Z0-9]{4,8})$/i);
  const role = url.searchParams.get('role') === 'host' ? 'host' : 'join';
  const id = cleanId(url.searchParams.get('id'));
  if (!m || !req.headers['sec-websocket-key']) { sock.end('HTTP/1.1 400 Bad Request\r\n\r\n'); return; }
  const accept = crypto.createHash('sha1').update(req.headers['sec-websocket-key'] + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').digest('base64');
  sock.write(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${accept}\r\n\r\n`);
  sock.setNoDelay(true);
  const code = m[1].toUpperCase();
  const peer = new Peer(sock);
  sock.on('data', (d) => peer.feed(d));
  sock.on('close', () => peer.close());
  sock.on('error', () => peer.close());
  const ip = (process.env.TRUST_PROXY && String(req.headers['x-forwarded-for'] || '').split(',')[0].trim()) || sock.remoteAddress || '?';
  const lim = net(ip), now = Date.now();
  const refuse = (message, counts) => { if (counts) lim.fail.push(Date.now()); peer.send(JSON.stringify({ type: 'error', message })); peer.close(); };
  if (lim.fail.length >= FAILS_PER_WINDOW) { refuse(`Too many link attempts from this network. Wait ${Math.ceil((FAIL_WINDOW - (now - lim.fail[0])) / 60000)} minute(s) and try again.`); return; }
  if (lim.conn.length >= CONN_PER_MIN) { refuse('Too many link attempts from this network. Wait a minute and try again.'); return; }
  lim.conn.push(now);
  let room = rooms.get(code);
  if (room && !room.host && !room.join && room.until < now) { rooms.delete(code); room = null; }
  if (!room) {
    if (role === 'join') { refuse('No room with that code. Check it with your partner.', true); return; }
    if (rooms.size >= MAX_ROOMS) { refuse('The link relay is full right now. Try again later.'); return; }
    room = { seats: {}, until: 0 }; rooms.set(code, room);
  }
  if (room.seats[role] && room.seats[role] !== id) { refuse(role === 'host' ? 'That room code is in use. Create a new room.' : 'That room already has two players. Ask your partner for a new code.', true); return; }
  const old = room[role];
  if (old && !old.closed) {
    if (id && old.id === id) old.close(); // the same phone coming back before its old connection closed
    else { refuse(role === 'host' ? 'That room already has a host.' : 'That room already has two players.', true); return; }
  }
  if (role === 'join' && !(room.host && !room.host.closed)) {
    if (id && room.seats.join === id) refuse('Waiting for the other player to come back…');
    else refuse('No room with that code. Check it with your partner.', true);
    return;
  }
  peer.id = id; room[role] = peer;
  if (id) room.seats[role] = id;
  room.until = now + SEAT_KEEP;
  const other = () => room[role === 'host' ? 'join' : 'host'];
  const budget = { m: BURST_MSGS, b: BURST_BYTES, t: Date.now() };
  peer.onmsg = (data, bin) => {
    if (!bin) return;
    const t = Date.now(), dt = (t - budget.t) / 1000; budget.t = t;
    budget.m = Math.min(BURST_MSGS, budget.m + dt * MSGS_PER_S) - 1; budget.b = Math.min(BURST_BYTES, budget.b + dt * BYTES_PER_S) - data.length;
    if (budget.m < 0 || budget.b < 0) { peer.send(JSON.stringify({ type: 'error', message: 'Too much link traffic from this phone. Connect again.' })); peer.close(); return; }
    const o = other(); if (o && !o.closed) o.send(data, true);
  };
  peer.onclose = () => {
    if (room[role] === peer) delete room[role];
    room.until = Date.now() + SEAT_KEEP;
    const o = other(); if (o && !o.closed && !room[role]) o.send(JSON.stringify({ type: 'peer', state: 'left' })); // not when this phone already came back
  };
  const o = other();
  if (o && !o.closed) { o.send(JSON.stringify({ type: 'peer', state: 'joined' })); peer.send(JSON.stringify({ type: 'peer', state: 'joined' })); }
});
server.listen(PORT, () => console.log(`Kestrel relay on :${PORT}`));
