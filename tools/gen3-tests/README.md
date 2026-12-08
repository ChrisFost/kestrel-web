# Gen 3 data tests

No game ROM is used. `make_fixture.py` lays out the Gen 3 data tables from the text of the
pret decompilation (clone https://github.com/pret/pokeemerald to /tmp/ref/pokeemerald, read only,
nothing is built) into a fake 16 MB file at odd offsets, so `app/editor/gen3.js` has to find
every table by signature the same way it does in a real cartridge.

    python3 make_fixture.py /tmp/g3/fake-emerald.gba
    python3 make_fixture_maps.py /tmp/g3/fake-emerald.gba   # adds maps, warps, connections, wild encounters, map names
    node rom_test.js          # names, base stats, moves, type chart, learnsets, dex numbers, Pokémon encrypt/decrypt
    node save_live_test.js    # save slots/sections/checksums, party/boxes/bag/money edits, live RAM party + battle finder

The fixture is a test file only: never commit or share it.
    node battle_test.js       # 300 computer-vs-computer Gen 3 battles (no crashes, no stuck turns)
    node real_rom_check.js your.gba [your.sav]   # read-only check against your own cartridge dump
