# GBA cheat device tests

`src/gba/gba_cheats.h` reads CodeBreaker, GameShark v1/v2 and Action Replay v3 / GameShark SP codes.

    g++ -std=c++17 -I../../src/gba cheat_test.cpp ../../src/gba/gba_cheat_tables.cpp -o /tmp/cheat_test && /tmp/cheat_test

Action Replay v3 behaviour is also checked against mGBA's own test expectations (446 checks):

    git clone --depth 1 --filter=blob:none --sparse https://github.com/mgba-emu/mgba /tmp/mgba
    (cd /tmp/mgba && git sparse-checkout set src/gba/test)
    python3 mgba_par3_tests.py /tmp/mgba/src/gba/test/cheats.c /tmp/mg.cpp
    g++ -std=c++17 -I../../src/gba /tmp/mg.cpp ../../src/gba/gba_cheat_tables.cpp -o /tmp/mg && /tmp/mg

A real Emerald master code (D8BAE4D9 4864DCE5 / A86CDBA5 19BA49B3) decrypts to the hook C40005EC and
the game ID "BPEE" + 001DC0DE, which confirms the Action Replay key.
