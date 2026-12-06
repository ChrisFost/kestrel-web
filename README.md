# Kestrel

A Game Boy, Game Boy Color and Game Boy Advance player that runs in Safari and installs to the iPhone Home Screen.
Written from public hardware documentation (Pan Docs, GBATEK).

**No games, BIOS files or saves are included.** Add your own game files from the Files app; they and your saves stay
on your device (browser storage) and can be exported as `.sav` files.

- Install: open the site in Safari, tap Share, then Add to Home Screen. The first time you open it from the Home Screen,
  iPhone may briefly show the usual "Safari is not connected to the internet" message. Wait a few seconds and Kestrel loads.
- Link cable (trade/battle, Game Boy / Color): Menu > Link cable, then create a room or join with the code.
  Needs a relay (see DEPLOY.md).

## Kestrel Blue

A Pokémon Blue hack you build from your own game: PureBlue 2.7.8 (PureRGB by Vortyne) plus a physical/special split and
an Ultra Ball fix. In the app, tap **Make Kestrel Blue**. On a computer, use `kestrel-blue/kestrel_blue.py`.
Want plain PureBlue instead? Get it from the [official PureRGB 2.7.8 release](https://github.com/Vortyne/pureRGB/releases/tag/v2.7.8).
To build your own changes on top of it, see [kestrel-blue/README.md](kestrel-blue/README.md).

## Check your own game file

Kestrel Blue needs the original **Pokémon Blue (USA, Europe)**. You can check your own dump with any checksum tool:

| | |
|---|---|
| CRC32 | `d6da8a1a` |
| SHA-1 | `d7037c83e1ae5b39bde3c30787637ba1d4c48ce2` |

The app and `kestrel_blue.py` run this check automatically and tell you if a file is a different or modified version.
Use a game you own and dumped yourself; Kestrel doesn't link to or provide game files.

## Use it for your own projects

Kestrel's code is free to use, change and share under the [MIT license](LICENSE). Adapt the emulator, the side panels,
the guide or the patch builder for other games, or build your own hack on top of Kestrel Blue. The PureRGB-derived
parts keep their original authors' terms (see [LICENSE](LICENSE)).
