#!/bin/bash
# Kestrel 3DS core for the phone app (runs in a Web Worker):
#   app/kestrel-3ds.{js,wasm}     one thread (any browser)
#   app/kestrel-3ds-mt.{js,wasm}  threaded drawing (needs cross-origin isolation, which sw.js provides)
set -e
cd "$(dirname "$0")"
COMMON="-O3 -std=c++17 -flto -msimd128 -fno-exceptions -DNDEBUG core/wasm3ds.cpp src/n3ds/*.cpp
  -sMODULARIZE=1 -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=384MB -sSTACK_SIZE=4MB -sFORCE_FILESYSTEM=1
  -sEXPORTED_RUNTIME_METHODS=HEAPU8,HEAP16,HEAPU32,UTF8ToString,stringToNewUTF8,FS,wasmMemory -sEXPORTED_FUNCTIONS=_malloc,_free"
em++ $COMMON -o app/kestrel-3ds.js -sEXPORT_NAME=Kestrel3DS -sMAXIMUM_MEMORY=2GB -sENVIRONMENT=worker,node &
# threads: pool started before main so the drawing threads exist when the game first draws (a worker can't wait for a new one)
em++ $COMMON -pthread -o app/kestrel-3ds-mt.js -sEXPORT_NAME=Kestrel3DSMT -sMAXIMUM_MEMORY=1GB -sENVIRONMENT=worker,node \
  -sPTHREAD_POOL_SIZE='Math.max(1,Math.min(((typeof navigator!="undefined"&&navigator.hardwareConcurrency)||4)-1,6))' &
wait
# helper threads must load the core script itself, not k3ds-worker.js (which imported it)
sed -i 's#_scriptName=self.location.href;#_scriptName=new URL("kestrel-3ds-mt.js",self.location.href).href;#' app/kestrel-3ds-mt.js
grep -q 'new URL("kestrel-3ds-mt.js"' app/kestrel-3ds-mt.js || { echo "pthread script name patch failed"; exit 1; }
ls -la app/kestrel-3ds*.js app/kestrel-3ds*.wasm
