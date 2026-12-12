# Kestrel

A Game Boy, Game Boy Color, Game Boy Advance, Nintendo DS and (experimental) Nintendo 3DS player that runs in the
browser: on an iPhone (Safari, installed to the Home Screen) and on a computer. **Play it:**
https://chrisfost.github.io/kestrel-web/

The emulator cores are Kestrel's own C++ code, written from public hardware documentation (Pan Docs, GBATEK,
3dbrew), compiled to WebAssembly. JavaScript runs the app around them: library, controls, sound, storage,
profiles, link play and the Pokémon tools.

**No games, BIOS or firmware files, keys or saves are included.** Add your own game files; see
[Your data](#your-data-what-stays-on-your-device-and-what-doesnt) for where they live.

## What it does

| System | Core | Status |
|---|---|---|
| Game Boy / Game Boy Color | `src/gb` | Plays the games we use daily (Pokémon Red/Blue/PureRGB and others). Link cable trades and battles. |
| Game Boy Advance | `src/gba` | Built-in BIOS replacement (or add your own BIOS dump). Real-time clock, flash saves. Link play for trades and battles. |
| Nintendo DS | `src/nds` | Direct boot (no BIOS or firmware needed), touch screen, both screens (portrait) or one big screen (landscape). Large games are read in pages. Wireless link play (tested with Pokémon White 2 Union Room trades and battles). |
| Nintendo 3DS | `src/n3ds` | **Experimental.** High-level emulation of the system software. Needs your own `aes_keys.txt` for encrypted games (Settings). Uses several CPU threads when the browser allows. Slow on phones; Pokémon Ultra Sun is the game we test. |

Everywhere:

- **Player profiles**: one profile per person, holding their saves and save states for every game.
  "Who's playing?" at start; switch with the 👤 button.
- **Saves**: battery saves are kept automatically. Export or import `.sav` files any time; Settings >
  **Back up all saves** exports everything. Save states (Menu > Save state / Load state) and rewind.
- **Controls**: on-screen pad on phones (D-pad or stick mode), keyboard and gamepad on computers, fast forward,
  frame skip for DS/3DS.
- **Cheats**: Game Boy (GameShark/Game Genie), GBA (GameShark, Action Replay, CodeBreaker, raw RAM writes) with
  named presets for some games.
- **Pokémon tools** (they read data from your own game file; nothing is bundled):
  - Tap to walk and tap to talk: tap a spot, person, sign or PC and your character walks there (Gen 1, Gen 3,
    White 2 walking). Tap items and party Pokémon in menus.
  - Info panels next to the game screen: battle info, party stats, area encounters, guide map, living dex.
  - Save editors: Gen 1 (Red/Blue/PureRGB), Gen 3 (Ruby/Sapphire/Emerald/FireRed/LeafGreen), Gen 5
    (Black 2/White 2). The editor keeps a backup of your save from before each edit.
  - Battle simulators against the computer or a friend (room code), with rule sets.
- **Kestrel Blue**: builds a Pokémon Blue hack from your own game (see below).

## Your data: what stays on your device, and what doesn't

| | Where it is | Leaves your device? |
|---|---|---|
| Game files (ROMs), BIOS, 3DS keys | This browser's storage on your device (IndexedDB, plus the private file system for big 3DS games) | **Never.** Kestrel Blue is also built on the device. |
| Saves, save states, profiles, cheats, settings | This browser's storage | **Never**, unless you export them yourself |
| Link play (trades, battles, 2-player battle simulator) | Sent through the link relay to the other player | **Yes, while linked.** See below. |

What the relay carries while two players are linked:

- **Game Boy / Color**: the link-cable bytes the two games exchange, plus each app's version and game name.
- **GBA and DS link play**: each phone runs *both* games side by side, so at the start each phone sends the other a
  **snapshot of its game's current state** (a save state: it contains your in-game progress, party, trainer
  name and so on, but not the game file). After that, only button presses and touch positions travel.
- **Battle simulators**: your team and your moves.

The relay only passes messages between the two players in a room. It doesn't store them or look inside them.
The only thing it remembers is which phone (by a random link id that Kestrel makes on your phone) sits in each
seat of a room, for 30 minutes, so nobody else can take your seat while your phone reconnects. The relay sees your
internet address, as every website does, and uses it only for rate limits. Messages go over an encrypted
connection (`wss://`). Use the relay only with people you choose to link with.

**Back up your saves.** Browser storage is not a backup: the phone can clear it when space runs low, or when
Safari's website data is cleared. Export your saves now and then (Settings > Back up all saves) to Files or
iCloud Drive. Kestrel reminds you if you haven't for two weeks.

## Link play and the relay

Menu > **Link cable**: one player creates a room and gets a 6-character code, the other types it and taps Join.
The relay (`relay/`, a small Cloudflare Worker or Node server) protects rooms:

- 6-character room codes (about a billion possibilities);
- per network: at most 120 connections a minute and 30 wrong codes or refused seats per 10 minutes;
- each room holds exactly two phones, and each seat stays with the phone that took it;
- per connection: messages up to 256 KB and a generous traffic budget, so a stuck or hostile client can't flood a room.

How to host your own relay: [DEPLOY.md](DEPLOY.md).

## Install

- **iPhone**: open the site in Safari, tap Share, then **Add to Home Screen**. The first time you open it from the
  Home Screen, iPhone may briefly show "Safari is not connected to the internet". Wait a few seconds and Kestrel loads.
- **Computer**: open the site in Chrome, Edge, Firefox or Safari. Installing it as an app is optional.

## Compatibility and test results

Results from public hardware test ROMs, run on the same core source code (headless test runner). Last runs in
December 2026.

| System | Test suite | Result |
|---|---|---|
| Game Boy | Blargg `cpu_instrs`, `instr_timing`, `mem_timing` 1 + 2, `halt_bug`, `interrupt_time`, `cgb_sound` | Pass |
| Game Boy | `dmg-acid2`, `cgb-acid2` (picture tests) | Pixel-exact |
| Game Boy | Mooneye test suite | 84 of 100 pass (the rest are cycle-exact timing corner cases) |
| GBA | jsmolka `gba-tests` (arm, thumb, memory, bios, save types) | All pass |
| GBA | armwrestler | All pass |
| GBA | nba-emu hardware tests | Cycle-exact timing tests fail |
| DS | rockwrestler | 22 of 22 pass |
| 3DS | Homebrew test programs; Pokémon Ultra Sun | Boots and plays; not yet measured against test suites |

Real games we play on it: Pokémon Blue/PureBlue (GB), Emerald (GBA), White 2 (DS), Ultra Sun (3DS, experimental).
Other games may have problems; issues with details are welcome.

## Memory use (DS and 3DS)

Peak memory measured in December 2026 with `tools/memprobe` (the phone app's WebAssembly cores run in Node on a
Linux PC; Safari adds its own overhead on top). WebAssembly memory only grows, so these are peaks.

| Game | Phase | Game file in memory | Core (WebAssembly) memory | Total, roughly |
|---|---|---|---|---|
| Pokémon White 2 (DS, 274 MB file) | Start | 274 MB | 64 MB | ~340 MB |
| | 1 minute of play, rewind buffer full | 274 MB | 133 MB | ~410 MB |
| | Save state saved and loaded | 274 MB | 159 MB | ~435 MB |
| | DS link play (both consoles on one phone, same game) | 274 MB | 159 MB | ~435 MB |
| Pokémon Ultra Sun (3DS, 1 thread) | 1 minute of play | read in pieces (cache up to 64 MB) | 384 MB | ~380-450 MB |
| Pokémon Ultra Sun (3DS, 4 threads) | 1 minute of play | read in pieces (cache up to 64 MB) | 384 MB | ~500-560 MB |

What this means: the whole DS game file is kept in memory (the core reads pages from it), so a big DS game costs
its file size. DS link play with two *different* games adds the second game's file size. Newer iPhones handle these
amounts; older iPhones with less memory may close the page during DS link play or 3DS games. The 3DS core starts
with a fixed 384 MB block and did not need more in our test.

## Kestrel Blue

A Pokémon Blue hack you build from your own game: PureBlue 2.7.8 (PureRGB by Vortyne) plus a physical/special split and
an Ultra Ball fix. In the app, tap **Make Kestrel Blue**. On a computer, use `kestrel-blue/kestrel_blue.py`.
Want plain PureBlue instead? Get it from the [official PureRGB 2.7.8 release](https://github.com/Vortyne/pureRGB/releases/tag/v2.7.8).
To build your own changes on top of it, see [kestrel-blue/README.md](kestrel-blue/README.md).

### Check your own game file

Kestrel Blue needs the original **Pokémon Blue (USA, Europe)**. You can check your own dump with any checksum tool:

| | |
|---|---|
| CRC32 | `d6da8a1a` |
| SHA-1 | `d7037c83e1ae5b39bde3c30787637ba1d4c48ce2` |

The app and `kestrel_blue.py` run this check automatically and tell you if a file is a different or modified version.
Use a game you own and dumped yourself; Kestrel doesn't link to or provide game files.

## License: free, non-commercial

Kestrel is under the [Kestrel Non-Commercial License](LICENSE). In short: anyone may use, study, change and share
it for free, but **nobody may sell it or make money from it in any way** (no paid apps, hosting, subscriptions, ads
or donations), and every shared or hosted version, changed or not, must stay under the same license with its full
source available. Commercial use needs the author's written permission.

Because it forbids commercial use, this is a *source-available* license, not an OSI "open source" license.
Third-party parts keep their own licenses: see [NOTICE.md](NOTICE.md). Earlier versions of this repository were
published under the MIT license; copies of those versions that people already have keep that license.

Contributions are welcome through pull requests: see [CONTRIBUTING.md](CONTRIBUTING.md).
