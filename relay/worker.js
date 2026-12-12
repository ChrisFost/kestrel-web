// Kestrel link relay for Cloudflare Workers (free plan, Durable Objects with SQLite storage).
// Same protocol as server.mjs: wss://<worker>/room/CODE?role=host|join&id=<phone id>
//
// What it carries: only the link messages of two players in the same room (button presses, link-cable
// bytes and, when GBA/DS link play starts, each game's starting snapshot). It stores nothing about
// them; the only thing kept is which phone ids hold a room, for 30 minutes, so nobody else can take
// a player's seat while their phone reconnects.
//
// Protection:
// - per network (IP): at most CONN_PER_MIN connections a minute, and at most FAILS_PER_WINDOW wrong
//   room codes / refused seats per FAIL_WINDOW (then that network waits). Stops code guessing.
// - a room has one host and one partner. The first phone to sit in a seat keeps it (by its phone id)
//   until the room has been empty for 30 minutes; the same phone may reconnect, others are refused.
// - per connection: messages up to MAX_MSG bytes and a generous message/byte budget per second.
const CONN_PER_MIN = 120, FAILS_PER_WINDOW = 30, FAIL_WINDOW = 10 * 60 * 1000;
const SEAT_KEEP = 30 * 60 * 1000;
const MAX_MSG = 256 * 1024, BURST_MSGS = 6000, MSGS_PER_S = 1500, BURST_BYTES = 48 << 20, BYTES_PER_S = 8 << 20;
const CODE = /^\/room\/([A-Z0-9]{4,8})$/i;

function refuse(message, headers) {
  const [client, server] = Object.values(new WebSocketPair());
  server.accept(); server.send(JSON.stringify({ type: 'error', message })); server.close(1000, 'refused');
  return new Response(null, { status: 101, webSocket: client, headers });
}
const cleanId = (s) => String(s || '').replace(/[^A-Za-z0-9_-]/g, '').slice(0, 40);

export default {
  async fetch(req, env) {
    const url = new URL(req.url);
    const m = url.pathname.match(CODE);
    if (!m) return new Response('Kestrel link relay\n', { headers: { 'access-control-allow-origin': '*' } });
    if (req.headers.get('Upgrade') !== 'websocket') return new Response('Expected WebSocket', { status: 426 });
    const ip = req.headers.get('CF-Connecting-IP') || 'unknown';
    const lim = env.LIMITS ? env.LIMITS.get(env.LIMITS.idFromName(ip)) : null;
    if (lim) {
      const r = await (await lim.fetch('https://limits/hit')).json();
      if (!r.ok) return refuse(`Too many link attempts from this network. Wait ${Math.ceil(r.wait / 60000)} minute(s) and try again.`);
    }
    const res = await env.ROOMS.get(env.ROOMS.idFromName(m[1].toUpperCase())).fetch(req);
    if (lim && res.headers.get('x-kestrel-refused') === 'count') await lim.fetch('https://limits/fail');
    return res;
  },
};

// One per network address: connection and failure counters (kept in storage, so they survive eviction).
export class Limits {
  constructor(state) { this.state = state; }
  async fetch(req) {
    const now = Date.now(), s = this.state.storage;
    const c = (await s.get('c')) || { conn: [], fail: [] };
    c.conn = c.conn.filter((t) => now - t < 60000); c.fail = c.fail.filter((t) => now - t < FAIL_WINDOW);
    let out = { ok: true, wait: 0 };
    if (new URL(req.url).pathname === '/fail') c.fail.push(now);
    else if (c.fail.length >= FAILS_PER_WINDOW) out = { ok: false, wait: FAIL_WINDOW - (now - c.fail[0]) };
    else if (c.conn.length >= CONN_PER_MIN) out = { ok: false, wait: 60000 - (now - c.conn[0]) };
    else c.conn.push(now);
    await s.put('c', c);
    await s.setAlarm(now + FAIL_WINDOW + 1000);
    return Response.json(out);
  }
  async alarm() { await this.state.storage.deleteAll(); }
}

export class Room {
  constructor(state) { this.state = state; this.budget = new Map(); }
  async fetch(req) {
    const url = new URL(req.url);
    const role = url.searchParams.get('role') === 'host' ? 'host' : 'join';
    const id = cleanId(url.searchParams.get('id'));
    const now = Date.now(), s = this.state.storage;
    let seats = (await s.get('seats')) || {};
    const peers = this.state.getWebSockets();
    if (!peers.length && seats.until && seats.until < now) seats = {};
    const sockOf = (r) => peers.find((ws) => this.state.getTags(ws).includes(r));
    const idOf = (ws) => { const t = this.state.getTags(ws).find((x) => x.startsWith('id:')); return t ? t.slice(3) : ''; };
    const count = { 'x-kestrel-refused': 'count' }, quiet = { 'x-kestrel-refused': 'quiet' };
    const taken = seats[role] && seats[role] !== id;
    if (taken) return refuse(role === 'host' ? 'That room code is in use. Create a new room.' : 'That room already has two players. Ask your partner for a new code.', count);
    const old = sockOf(role);
    if (old) {
      // the same phone coming back (its old connection hasn't closed yet): swap it in
      if (id && idOf(old) === id) { try { old.close(1000, 'replaced'); } catch (_) { /* gone */ } }
      else return refuse(role === 'host' ? 'That room already has a host.' : 'That room already has two players.', count);
    }
    const host = sockOf('host');
    if (role === 'join' && !host) {
      return seats.join === id && id ? refuse('Waiting for the other player to come back…', quiet) : refuse('No room with that code. Check it with your partner.', count);
    }
    const [client, server] = Object.values(new WebSocketPair());
    this.state.acceptWebSocket(server, [role, 'id:' + id]);
    if (id) seats[role] = id;
    seats.until = now + SEAT_KEEP;
    await s.put('seats', seats);
    const other = this.state.getWebSockets(role === 'host' ? 'join' : 'host')[0];
    if (other) { const msg = JSON.stringify({ type: 'peer', state: 'joined' }); other.send(msg); server.send(msg); }
    return new Response(null, { status: 101, webSocket: client });
  }
  // the socket in the other seat (never this phone's own replaced connection)
  other(ws) {
    const mine = this.state.getTags(ws).includes('host') ? 'host' : 'join';
    return this.state.getWebSockets(mine === 'host' ? 'join' : 'host').find((w) => w.readyState === 1);
  }
  // token bucket per connection: big bursts (a DS snapshot, a resend after reconnecting) are fine
  allow(ws, n) {
    const now = Date.now();
    let b = this.budget.get(ws);
    if (!b) { b = { m: BURST_MSGS, b: BURST_BYTES, t: now }; this.budget.set(ws, b); }
    const dt = (now - b.t) / 1000; b.t = now;
    b.m = Math.min(BURST_MSGS, b.m + dt * MSGS_PER_S) - 1; b.b = Math.min(BURST_BYTES, b.b + dt * BYTES_PER_S) - n;
    return b.m >= 0 && b.b >= 0;
  }
  webSocketMessage(ws, data) {
    if (typeof data === 'string') return; // only binary link messages are forwarded
    if (data.byteLength > MAX_MSG || !this.allow(ws, data.byteLength)) {
      try { ws.send(JSON.stringify({ type: 'error', message: 'Too much link traffic from this phone. Connect again.' })); ws.close(1008, 'limit'); } catch (_) { /* gone */ }
      return;
    }
    const o = this.other(ws); if (o) o.send(data);
  }
  async webSocketClose(ws) {
    this.budget.delete(ws);
    const role = this.state.getTags(ws).includes('host') ? 'host' : 'join';
    const back = this.state.getWebSockets(role).some((w) => w !== ws && w.readyState === 1); // this phone already came back
    const o = this.other(ws); if (o && !back) o.send(JSON.stringify({ type: 'peer', state: 'left' }));
    const seats = (await this.state.storage.get('seats')) || {};
    seats.until = Date.now() + SEAT_KEEP; await this.state.storage.put('seats', seats);
  }
  async webSocketError(ws) { await this.webSocketClose(ws); }
}
