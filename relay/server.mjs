// Kestrel link relay (Node 18+, no dependencies). Pairs two players by room code and
// forwards binary link-cable messages between them.
//   node server.mjs [port]      ->  ws://host:port/room/CODE?role=host|join
import http from 'node:http';
import crypto from 'node:crypto';

const PORT = +(process.argv[2] || process.env.PORT || 8787);
const rooms = new Map(); // code -> { host, join }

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
      if (len > 1 << 20) { this.close(); return; }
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
  const m = url.pathname.match(/^\/room\/([A-Z0-9]{3,8})$/i);
  const role = url.searchParams.get('role') === 'host' ? 'host' : 'join';
  if (!m || !req.headers['sec-websocket-key']) { sock.end('HTTP/1.1 400 Bad Request\r\n\r\n'); return; }
  const accept = crypto.createHash('sha1').update(req.headers['sec-websocket-key'] + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').digest('base64');
  sock.write(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${accept}\r\n\r\n`);
  sock.setNoDelay(true);
  const code = m[1].toUpperCase();
  const peer = new Peer(sock);
  sock.on('data', (d) => peer.feed(d));
  sock.on('close', () => peer.close());
  sock.on('error', () => peer.close());
  let room = rooms.get(code);
  if (!room) { room = {}; rooms.set(code, room); }
  if (room[role] && !room[role].closed) { peer.send(JSON.stringify({ type: 'error', message: 'That room already has a ' + role + '.' })); peer.close(); return; }
  if (role === 'join' && !room.host) { peer.send(JSON.stringify({ type: 'error', message: 'No room with that code. Check it with your partner.' })); peer.close(); return; }
  room[role] = peer;
  const other = () => room[role === 'host' ? 'join' : 'host'];
  peer.onmsg = (data, bin) => { const o = other(); if (o && !o.closed && bin) o.send(data, true); };
  peer.onclose = () => {
    if (room[role] === peer) delete room[role];
    const o = other(); if (o && !o.closed) o.send(JSON.stringify({ type: 'peer', state: 'left' }));
    if (!room.host && !room.join) rooms.delete(code);
  };
  const o = other();
  if (o && !o.closed) { o.send(JSON.stringify({ type: 'peer', state: 'joined' })); peer.send(JSON.stringify({ type: 'peer', state: 'joined' })); }
});
server.listen(PORT, () => console.log(`Kestrel relay on :${PORT}`));
