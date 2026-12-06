# Kestrel Blue

Kestrel Blue is **PureBlue 2.7.8** (the [PureRGB](https://github.com/Vortyne/pureRGB) hack by Vortyne) with two changes from Kestrel:

- **Physical/special split.** Each damaging move has its own category, as in Gen 4 and later. Gen 1 still has a single
  Special stat, so special moves use Special against Special. See [source/SPLIT_NOTES.txt](source/SPLIT_NOTES.txt) for the list of moves.
- **Ultra Ball fix.** The Ultra Ball now gets the HP bonus it was meant to have.

**Kestrel Blue Classic** has only the Ultra Ball fix, with no split. Both versions use the same code layout, so one save works with either.

**No game files are included.** This folder holds only Kestrel's own small patches. You need your own copy of the game.

## Want plain PureBlue?

Get it from the official release: **[PureRGB 2.7.8 on GitHub](https://github.com/Vortyne/pureRGB/releases/tag/v2.7.8)**
(file `Pokemon_PureBlue_v2.7.8.bps`). All credit for PureBlue goes to Vortyne and the PureRGB contributors, and
PureRGB is built on the [pret/pokered](https://github.com/pret/pokered) disassembly.

## Make it

You need **one** of these:
- your own **Pokémon Blue** (USA/Europe, `.gb`, CRC32 `d6da8a1a`, SHA-1 `d7037c83e1ae5b39bde3c30787637ba1d4c48ce2`) plus the official
  `Pokemon_PureBlue_v2.7.8.bps` from the link above, or
- the official **PureBlue 2.7.8** `.gbc` (sha1 `2bda54862e47baa913ec270e7e73ac6e4143c0e8`).

**In the browser or on an iPhone:** open [Kestrel](https://chrisfost.github.io/kestrel-web/), tap **Make Kestrel Blue**,
pick your file, and pick the PureBlue patch if it asks. The game is built on your device and added to your games.
Nothing is uploaded.

**On a computer (Python 3, no installs):**

```
python3 kestrel_blue.py Blue.gb --bps Pokemon_PureBlue_v2.7.8.bps
python3 kestrel_blue.py PureBlue.gbc
```

This writes `KestrelBlue.gbc`, `KestrelBlueClassic.gbc` and `PureBlue-2.7.8.gbc` next to your file (`--only split|classic|pure`
to make just one). Every result is checked by hash. Expected results:

| File | sha1 |
|---|---|
| KestrelBlue.gbc | `9a759ebe7d29794b6b050524cfc8c8eef49b945d` |
| KestrelBlueClassic.gbc | `04e1406ea14a723e40d1d4cf12d5833d4009aaf5` |

**Any patcher works too.** Apply `kestrel-blue.ips` or `kestrel-blue-classic.ips` to PureBlue 2.7.8 with
Rom Patcher JS, Floating IPS or Lunar IPS.

## Build on top of it

The source changes are plain diffs against PureRGB `v2.7.8`:

- [source/kestrel-blue.diff](source/kestrel-blue.diff): the split (`IsMoveSpecial` in `home.asm`, enabled by `DEF _PSSPLIT`
  in `includes.asm`) plus the Ultra Ball fix
- [source/kestrel-blue-classic.diff](source/kestrel-blue-classic.diff): the Ultra Ball fix only

```
git clone https://github.com/Vortyne/pureRGB && cd pureRGB && git checkout v2.7.8
git apply /path/to/kestrel-blue/source/kestrel-blue.diff
make blue            # needs RGBDS 1.0 or newer; see PureRGB's INSTALL.md
```

After that, make your own changes and share them as a patch made against `KestrelBlue.gbc`. Don't share the game file itself.
To add or remove a move from the special list, edit `SpecialMovesList` in `home.asm`.
