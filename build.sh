#!/bin/bash
# Builds the WebAssembly core into app/. Needs emsdk (source emsdk_env.sh first).
set -e
cd "$(dirname "$0")"
SRC=${SRC:-src}
em++ -O3 -std=c++17 -flto -msimd128 -fno-exceptions -DNDEBUG core/wasm_api.cpp $SRC/gb/*.cpp $SRC/gba/*.cpp $SRC/nds/*.cpp -o app/kestrel-core.js \
  -sMODULARIZE=1 -sEXPORT_NAME=KestrelCore -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=64MB -sENVIRONMENT=web,worker,node -sSTACK_SIZE=1MB \
  -sEXPORTED_RUNTIME_METHODS=HEAPU8,HEAP16,HEAPU32,UTF8ToString,stringToNewUTF8 -sEXPORTED_FUNCTIONS=_malloc,_free
ls -la app/kestrel-core.*
