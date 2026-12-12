# Third-party parts and notices

Kestrel's own code is under the [Kestrel Non-Commercial License](LICENSE). These parts are not Kestrel's own
and keep their original licenses. If you share Kestrel, keep this file with it.

| Part | Where | Origin | License |
|---|---|---|---|
| GameShark / Action Replay reseed tables | `src/gba/gba_cheat_tables.cpp` | mGBA, Copyright (c) 2013-2015 Jeffrey Pfau | [Mozilla Public License 2.0](https://mozilla.org/MPL/2.0/) (that file only) |
| Emscripten runtime (JavaScript glue and C/C++ library code compiled into the WebAssembly builds) | `app/kestrel-core.js`, `app/kestrel-3ds*.js`, the `.wasm` files | [Emscripten](https://github.com/emscripten-core/emscripten) | MIT / University of Illinois NCSA (see the Emscripten repository) |
| PureRGB changes in the Kestrel Blue patches | `kestrel-blue/source/*.diff`, `kestrel-blue/*.ips`, `app/patches/*.ips` | [PureRGB](https://github.com/Vortyne/pureRGB) by Vortyne, built on [pret/pokered](https://github.com/pret/pokered) | Their authors' own terms (see those repositories). Kestrel's own additions (physical/special split, Ultra Ball fix) are under Kestrel's license. |

Files that state a different license in their header follow that header.

## Game content

Kestrel contains no games, ROMs, BIOS or firmware files, keys, saves or game artwork. Most game data the editors and
guides need is read at run time from the player's own game file; the DS editor carries a table of game facts
(species names, base stats, moves) in `app/editor/gen5data.json`. Pokémon and the game names mentioned in Kestrel
are trademarks of Nintendo, Creatures Inc. and GAME FREAK inc. Kestrel is not affiliated with or endorsed by them.
