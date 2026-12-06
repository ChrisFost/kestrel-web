#!/bin/bash
# Builds the WebAssembly core into web/app/. Needs emsdk (source emsdk_env.sh first).
set -e
cd "$(dirname "$0")"
em++ -O3 -std=c++17 -flto core/wasm_api.cpp ../src/gb/*.cpp ../src/gba/*.cpp -o app/kestrel-core.js \
  -sMODULARIZE=1 -sEXPORT_NAME=KestrelCore -sALLOW_MEMORY_GROWTH=1 -sENVIRONMENT=web \
  -sEXPORTED_RUNTIME_METHODS=HEAPU8,HEAP16,HEAPU32,UTF8ToString,stringToNewUTF8 -sEXPORTED_FUNCTIONS=_malloc,_free
ls -la app/kestrel-core.*
