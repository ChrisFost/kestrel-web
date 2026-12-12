# Contributing to Kestrel

Thanks for helping. Kestrel is free and stays free: it is under the [Kestrel Non-Commercial License](LICENSE)
(no selling, no paid services, no closed versions).

## How it works

- Open an issue first for anything big, so we can agree on the approach.
- Send changes as a pull request. Every pull request is reviewed, and only the maintainer (ChrisFost) merges.
- Keep pull requests small and focused, and say how you tested them (which game or test ROM, phone or computer,
  which browser).

## Rules for code

- **Your own work.** Kestrel's emulator code is written from public hardware documentation (Pan Docs, GBATEK,
  3dbrew and the like). Don't copy code from other emulators or projects unless its license allows it and you
  say so in the pull request; such code must keep its license header and be listed in [NOTICE.md](NOTICE.md).
- **No game content, ever.** Never add ROMs, BIOS or firmware files, encryption keys, saves, save states or game
  artwork, not even in tests. Test with freely licensed test ROMs or your own homebrew.
- **Nothing leaves the device unless it must.** Games and saves stay in the player's browser storage. Only link
  play goes through the relay; describe any new network traffic in the pull request.

## Contributor terms (sign-off)

By submitting a contribution, you agree to section 6 of the [LICENSE](LICENSE):

1. the contribution is your own work, or you have the right to submit it under these terms;
2. it is licensed to everyone under the Kestrel Non-Commercial License; and
3. you also give the maintainer a permanent, royalty-free license to use, change, distribute and sublicense it
   as part of Kestrel (so Kestrel can keep being maintained and shipped). You keep your copyright.

Show that you agree by adding a sign-off line to each commit (`git commit -s`):

    Signed-off-by: Your Name <you@example.com>

Pull requests without a sign-off can't be merged.
