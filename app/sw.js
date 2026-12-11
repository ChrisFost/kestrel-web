// Offline cache for the app shell. Game files and saves live in IndexedDB, never here.
const VERSION = 'kestrel-v48';
const SHELL = ['./', 'index.html', 'style.css', 'app.js', 'zip.js', 'audio-worklet.js', 'kestrel-core.js', 'kestrel-core.wasm', 'k3ds-worker.js', 'kestrel-3ds.js', 'kestrel-3ds.wasm',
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
    return r;
  }).catch(() => caches.match(e.request, { ignoreSearch: true })));
});
