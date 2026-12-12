// node -r ./wasmpeak.cjs <emscripten program> ... : prints the wasm memory size (= its peak, wasm memory
// never shrinks) and the process peak RSS when the program exits. Works for threaded builds too.
const mems = new Set();
const OrigMemory = WebAssembly.Memory;
WebAssembly.Memory = function (desc) { const mm = new OrigMemory(desc); mems.add(mm); return mm; };
WebAssembly.Memory.prototype = OrigMemory.prototype;
const grab = (r) => { const inst = r && (r.instance || r); const e = inst && inst.exports; if (e) for (const v of Object.values(e)) if (v instanceof OrigMemory) mems.add(v); return r; };
const oi = WebAssembly.instantiate; WebAssembly.instantiate = (...a) => oi(...a).then(grab);
if (WebAssembly.instantiateStreaming) { const os = WebAssembly.instantiateStreaming; WebAssembly.instantiateStreaming = (...a) => os(...a).then(grab); }
const OI = WebAssembly.Instance; WebAssembly.Instance = function (mod, imp) { return grab(new OI(mod, imp)); }; WebAssembly.Instance.prototype = OI.prototype;
let printed = false;
const report = () => {
  if (printed) return; printed = true;
  let w = 0; for (const mm of mems) { try { w = Math.max(w, mm.buffer.byteLength); } catch (_) {} }
  process.stderr.write(`[memprobe] wasm heap peak ${(w / 1048576).toFixed(0)} MB, process peak RSS ${(process.resourceUsage().maxRSS / 1024).toFixed(0)} MB\n`);
};
process.on('exit', report);
