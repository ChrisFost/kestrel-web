#!/bin/bash
# Peak memory of the phone app's DS and 3DS cores (Node stand-in for the browser). Read-only on games/saves.
cd "$(dirname "$0")" || exit 1
T=~/Games/DiceChessLab/kestrel-transfer
ROM="$(cat $T/ds/rom-path.txt)"
SAV=/tmp/memprobe-w2.sav; cp -f ~/Games/Kestrel/profiles/Christopher/PokemonWhite2Experien/PokemonWhite2Experien.sav $SAV 2>/dev/null || SAV=-
echo "=== DS White 2 ($ROM)"; TZ=America/Chicago node dsmem.mjs ./kestrel-core.js "$ROM" $SAV 3600 1800
US="$(ls ~/Games/Kestrel/roms/originals/phone-20261207/Folium/*.3ds | head -1)"
V=$T/web-3ds-test/v50; awk -v n=3600 '{t+=$1; if (t<=n) print}' $T/3ds/us-play2.script > /tmp/memprobe-us.txt
for mode in "st 1 k3n.js" "mt 4 k3n-mt.js"; do set -- $mode
  for N in 60 3600; do rm -rf /tmp/memprobe-u; echo "=== 3DS Ultra Sun $1 ($2 thread) $N frames"
    KESTREL_3DS_THREADS=$2 node -r ./wasmpeak.cjs $V/$3 "$US" --keys ~/Games/Kestrel/3ds/aes_keys.txt --user-dir /tmp/memprobe-u --rtc 1765400000 --frames $N --script /tmp/memprobe-us.txt 2>&1 | grep -E "memprobe|fps" | tail -2
  done; done
rm -rf /tmp/memprobe-u /tmp/memprobe-w2.sav
