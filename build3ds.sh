#!/bin/bash
# Kestrel 3DS core for the phone app (runs in a Web Worker): app/kestrel-3ds.js + .wasm
set -e
cd "$(dirname "$0")"
em++ -O3 -std=c++17 -flto -msimd128 -fno-exceptions -DNDEBUG core/wasm3ds.cpp src/n3ds/*.cpp -o app/kestrel-3ds.js \
  -sMODULARIZE=1 -sEXPORT_NAME=Kestrel3DS -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=384MB -sMAXIMUM_MEMORY=2GB \
  -sENVIRONMENT=worker,node -sSTACK_SIZE=4MB -sFORCE_FILESYSTEM=1 \
  -sEXPORTED_RUNTIME_METHODS=HEAPU8,HEAP16,HEAPU32,UTF8ToString,stringToNewUTF8,FS -sEXPORTED_FUNCTIONS=_malloc,_free
ls -la app/kestrel-3ds.*
