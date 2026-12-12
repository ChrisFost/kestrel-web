// Offline cache for the app shell. Game files and saves live in IndexedDB, never here.
const VERSION = 'kestrel-v54';
const SHELL = ['./', 'index.html', 'style.css', 'app.js', 'zip.js', 'audio-worklet.js', 'kestrel-core.js', 'kestrel-core.wasm', 'k3ds-worker.js', 'kestrel-3ds.js', 'kestrel-3ds.wasm', 'kestrel-3ds-mt.js', 'kestrel-3ds-mt.wasm',
  'manifest.webmanifest', 'icons/apple-touch-icon.png', 'icons/icon-192.png', 'icons/icon-512.png', 'cheats/index.json', 'cheats/pureblue.cht', 'config.js',
  'editor/editor.html', 'editor/gen3.js', 'editor/gen3battle.js', 'editor/gen3editor.html', 'gen3ui.js', 'g5ui.js', 'editor/gen5save.js', 'editor/gen5data.json', 'editor/dsedit.html', 'editor/pkbattle.js', 'editor/gen1save.js', 'editor/gen1layout.js', 'editor/gen1pic.js', 'editor/battle-engine.js', 'editor/battle.js',
  'patches/kestrelblue.js', 'patches/kestrel-blue.ips', 'patches/kestrel-blue-classic.ips'];
self.addEventListener('install', (e) => {
  e.waitUntil(caches.open(VERSION).then((c) => c.addAll(SHELL)).then(() => self.skipWaiting()));
});
self.addEventListener('activate', (e) => {
  e.waitUntil(caches.keys().then((ks) => Promise.all(ks.filter((k) => k !== VERSION).map((k) => caches.delete(k)))).then(() => self.clients.claim()));
});
self.addEventListener('fetch', (e) => {
  const u = new URL(e.request.url);
  if (e.request.method !== 'GET' || u.origin !== location.origin) return;
  // network first (so updates arrive), cache as the offline fallback
  e.respondWith(fetch(e.request, { cache: 'no-cache' }).then((r) => { // no-cache: always check GitHub for a newer file
    if (r.ok) { const copy = r.clone(); caches.open(VERSION).then((c) => c.put(e.request, copy)); }
    return isolate(r);
  }).catch(() => caches.match(e.request, { ignoreSearch: true }).then(isolate)));
});

// Cross-origin isolation: GitHub Pages can't send these headers, so the app adds them here. With them the phone
// lets the 3DS core use several cores at once (SharedArrayBuffer). Everything the app loads is its own, so nothing breaks.
function isolate(r) {
  if (!r || r.status === 0 || r.type === 'opaque' || r.type === 'opaqueredirect') return r;
  const h = new Headers(r.headers);
  h.set('Cross-Origin-Opener-Policy', 'same-origin');
  h.set('Cross-Origin-Embedder-Policy', 'require-corp');
  h.set('Cross-Origin-Resource-Policy', 'same-origin');
  return new Response(r.body, { status: r.status, statusText: r.statusText, headers: h });
}
