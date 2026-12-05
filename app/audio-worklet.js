// Plays interleaved stereo samples pushed from the main thread through a ring buffer.
class KestrelAudio extends AudioWorkletProcessor {
  constructor() {
    super();
    this.buf = new Float32Array(48000 * 2);
    this.rd = 0; this.wr = 0; this.count = 0; this.tick = 0;
    this.port.onmessage = (e) => {
      const d = e.data;
      if (d === 'clear') { this.rd = this.wr = this.count = 0; return; }
      const n = d.length, cap = this.buf.length;
      if (this.count + n > cap) return; // overflow: drop
      for (let i = 0; i < n; i++) { this.buf[this.wr] = d[i]; this.wr = (this.wr + 1) % cap; }
      this.count += n;
    };
  }
  process(inputs, outputs) {
    const out = outputs[0], L = out[0], R = out[1] || out[0], cap = this.buf.length;
    for (let i = 0; i < L.length; i++) {
      if (this.count >= 2) {
        L[i] = this.buf[this.rd]; R[i] = this.buf[(this.rd + 1) % cap];
        this.rd = (this.rd + 2) % cap; this.count -= 2;
      } else { L[i] = 0; R[i] = 0; }
    }
    if (++this.tick % 8 === 0) this.port.postMessage(this.count / 2);
    return true;
  }
}
registerProcessor('kestrel-audio', KestrelAudio);
