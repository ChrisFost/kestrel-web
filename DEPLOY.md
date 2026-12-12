# Kestrel web (iPhone) — build and hosting

Nothing in `app/` contains a ROM, BIOS or save. Players add their own files on the phone;
they stay in that phone's browser storage (IndexedDB) and can be exported as .sav files.

## Build
    source ~/emsdk/emsdk_env.sh && ./build.sh      # writes app/kestrel-core.js + .wasm

## Try locally
    cd app && python3 -m http.server 8080          # http://localhost:8080
    node relay/server.mjs 8787                       # link relay, Settings -> ws://localhost:8787

## Host the app (static files, HTTPS required for Home Screen install + offline)
Option A, Cloudflare Pages (free): `npx wrangler pages deploy app --project-name kestrel`
Option B, GitHub Pages: repository with `app/` + `deploy/github-pages/pages.yml` as `.github/workflows/pages.yml`
(free GitHub plans only serve Pages from public repositories).

## Host the link relay (needed only for trades/battles)
Cloudflare Workers (free, Durable Objects on SQLite):
    cd relay && npx wrangler deploy                  # prints https://kestrel-relay.<you>.workers.dev
Redeploy the same way after relay changes (the first deploy with rate limits adds the `Limits` Durable Object
through migration v2; nothing else to set up). Limits are constants at the top of `relay/worker.js` / `relay/server.mjs`.
Then set `window.KESTREL_RELAY = 'wss://kestrel-relay.<you>.workers.dev'` in app/config.js
(or paste it in the app's Settings). Any Node host also works: `node relay/server.mjs` (PORT env; TRUST_PROXY=1 behind a reverse proxy so limits use the real client address).

## On the iPhone
Open the site in Safari -> Share -> Add to Home Screen. Launch from the icon (full screen, works offline).
Add game -> pick a .gb/.gbc/.gba/.zip from Files. Long-press or tap a game for save export/import.
