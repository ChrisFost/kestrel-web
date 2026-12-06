// Kestrel link relay for Cloudflare Workers (free plan, Durable Objects with SQLite storage).
// Same protocol as server.mjs: wss://<worker>/room/CODE?role=host|join
export default {
  async fetch(req, env) {
    const url = new URL(req.url);
    // Pass-through for the official PureBlue 2.7.8 patch (PureRGB's own GitHub release), so the web app can
    // fetch it for the user (GitHub release downloads don't allow cross-site fetches). Only this one file.
    if (url.pathname === '/pureblue-2.7.8.bps') {
      const r = await fetch('https://github.com/Vortyne/pureRGB/releases/download/v2.7.8/Pokemon_PureBlue_v2.7.8.bps', { cf: { cacheTtl: 86400, cacheEverything: true } });
      return new Response(r.body, { status: r.status, headers: { 'content-type': 'application/octet-stream', 'access-control-allow-origin': '*', 'cache-control': 'public, max-age=86400' } });
    }
    const m = url.pathname.match(/^\/room\/([A-Z0-9]{3,8})$/i);
    if (!m) return new Response('Kestrel link relay\n', { headers: { 'access-control-allow-origin': '*' } });
    if (req.headers.get('Upgrade') !== 'websocket') return new Response('Expected WebSocket', { status: 426 });
    const id = env.ROOMS.idFromName(m[1].toUpperCase());
    return env.ROOMS.get(id).fetch(req);
  },
};

export class Room {
  constructor(state) { this.state = state; }
  async fetch(req) {
    const role = new URL(req.url).searchParams.get('role') === 'host' ? 'host' : 'join';
    const pair = new WebSocketPair();
    const [client, server] = Object.values(pair);
    const peers = this.state.getWebSockets();
    const has = (r) => peers.some((ws) => this.state.getTags(ws).includes(r));
    const reject = (message) => { server.accept(); server.send(JSON.stringify({ type: 'error', message })); server.close(1000, 'rejected'); return new Response(null, { status: 101, webSocket: client }); };
    if (has(role)) return reject('That room already has a ' + role + '.');
    if (role === 'join' && !has('host')) return reject('No room with that code. Check it with your partner.');
    this.state.acceptWebSocket(server, [role]);
    if (peers.length === 1) {
      const msg = JSON.stringify({ type: 'peer', state: 'joined' });
      peers[0].send(msg); server.send(msg);
    }
    return new Response(null, { status: 101, webSocket: client });
  }
  other(ws) { return this.state.getWebSockets().find((w) => w !== ws); }
  webSocketMessage(ws, data) { if (typeof data !== 'string') { const o = this.other(ws); if (o) o.send(data); } }
  webSocketClose(ws) { const o = this.other(ws); if (o) o.send(JSON.stringify({ type: 'peer', state: 'left' })); }
  webSocketError(ws) { this.webSocketClose(ws); }
}
