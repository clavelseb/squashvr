// Squash VR native shell, Linux test build: the driver. Loads the addon (build-linux/shell.node), runs the game's
// script from a built page, and plays the headset: head and hands each frame, the XR frames at a chosen rate,
// pictures of the eyes' layer (PNG) and the sound (WAV).
import { createRequire } from 'node:module';
import { readFileSync, writeFileSync, mkdtempSync } from 'node:fs';
import { deflateSync, crc32 } from 'node:zlib';
import { tmpdir } from 'node:os';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';

const HERE = dirname(fileURLToPath(import.meta.url));
const ROOT = join(HERE, '..');

// the game's script: the one <script> of the built page
export function gameFromPage(html) {
  const a = html.indexOf('<script>'), b = html.lastIndexOf('</script>');
  if (a < 0 || b < a) throw new Error('no <script> in the page');
  return html.slice(a + 8, b);
}

// frame layout (src/core/shell.h)
const F_TIME = 0, F_HEAD = 1, F_VIEW0 = 9, F_VIEW1 = 32, F_HAND0 = 55, F_HAND1 = 97, F_STAGE = 139, F_SIZE = 160;
const H_GRIP = 1, H_AIM = 9, H_BTN = 17, H_AXES = 38;

const qmul = (a, b) => ({ x: a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, y: a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
  z: a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, w: a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z });
const qrot = (q, v) => { const r = qmul(qmul(q, { x: v.x, y: v.y, z: v.z, w: 0 }), { x: -q.x, y: -q.y, z: -q.z, w: q.w }); return { x: r.x, y: r.y, z: r.z }; };
export const qyaw = (a) => ({ x: 0, y: Math.sin(a / 2), z: 0, w: Math.cos(a / 2) });
export const qpitch = (a) => ({ x: Math.sin(a / 2), y: 0, z: 0, w: Math.cos(a / 2) });
export { qmul };

function persp(fovy, aspect, n, f) {
  const t = 1 / Math.tan(fovy / 2), m = new Array(16).fill(0);
  m[0] = t / aspect; m[5] = t; m[10] = (f + n) / (n - f); m[11] = -1; m[14] = 2 * f * n / (n - f); return m;
}

export class Shell {
  constructor(opts = {}) {
    const require = createRequire(import.meta.url);
    this.n = require(opts.addon || process.env.SHELL_ADDON || join(ROOT, '..', 'build-linux', 'shell.node'));
    this.storage = opts.storage || join(mkdtempSync(join(tmpdir(), 'sqshell-')), 'storage.bin');
    this.st = {
      head: { p: { x: 0, y: 1.7, z: 0 }, q: { x: 0, y: 0, z: 0, w: 1 } },
      hands: [
        { p: { x: -0.25, y: 1.1, z: -0.3 }, q: { x: 0, y: 0, z: 0, w: 1 }, btn: [0, 0, 0, 0, 0, 0, 0], ax: [0, 0], on: true },
        { p: { x: 0.25, y: 1.1, z: -0.3 }, q: { x: 0, y: 0, z: 0, w: 1 }, btn: [0, 0, 0, 0, 0, 0, 0], ax: [0, 0], on: true },
      ],
    };
    this.time = 1000; this.fps = 90; this.frames = 0;
    this.sound = []; this.soundFrames = 0;
    this.F = new Float64Array(F_SIZE);
    this.timing = [];
    const game = opts.game || gameFromPage(readFileSync(opts.page, 'utf8'));
    const ok = this.n.init({
      prelude: readFileSync(join(ROOT, 'js', 'prelude.js'), 'utf8'),
      workerPrelude: readFileSync(join(ROOT, 'js', 'worker_prelude.js'), 'utf8'),
      game, init: opts.init || [], assets: join(ROOT, 'assets'), storage: this.storage, width: String(opts.width || 1280), height: String(opts.height || 720),
      quiet: opts.quiet ? 'true' : 'false', audio: opts.audio || 'manual',
    });
    this.ok = ok;
  }
  eval(code) { const r = JSON.parse(this.n.evalGame(code)); if (r && typeof r === 'object' && r.error) throw new Error('in the game: ' + r.error); return r; }
  info() { return this.n.info(); }
  logs() { return this.n.logs(); }
  // the page's own frames (no session yet): timers, rAF
  idle(n = 1, ms = 16) { for (let i = 0; i < n; i++) { this.time += ms; this.n.tick(); this.n.raf(this.time); this.pullSound(ms / 1000); } }
  async settle(ms = 50) { await new Promise((r) => setTimeout(r, ms)); this.n.tick(); }
  writeFrame() {
    const F = this.F, h = this.st.head;
    F.fill(0);
    F[F_TIME] = this.time;
    F[F_HEAD] = 1; F.set([h.p.x, h.p.y, h.p.z, h.q.x, h.q.y, h.q.z, h.q.w], F_HEAD + 1);
    const proj = persp(1.6, 1, 0.02, 60);
    [F_VIEW0, F_VIEW1].forEach((o, i) => {
      const off = qrot(h.q, { x: i ? 0.032 : -0.032, y: 0, z: 0 });
      F.set([h.p.x + off.x, h.p.y + off.y, h.p.z + off.z, h.q.x, h.q.y, h.q.z, h.q.w], o);
      F.set(proj, o + 7);
    });
    [F_HAND0, F_HAND1].forEach((o, i) => {
      const s = this.st.hands[i];
      if (!s.on) return;
      F[o] = 1; F[o + H_GRIP] = 1; F.set([s.p.x, s.p.y, s.p.z, s.q.x, s.q.y, s.q.z, s.q.w], o + H_GRIP + 1);
      F[o + H_AIM] = 1; F.set([s.p.x, s.p.y, s.p.z, s.q.x, s.q.y, s.q.z, s.q.w], o + H_AIM + 1);
      for (let b = 0; b < 7; b++) { const v = +s.btn[b] || 0; F[o + H_BTN + 3 * b] = v > 0.5 ? 1 : 0; F[o + H_BTN + 3 * b + 1] = v > 0 ? 1 : 0; F[o + H_BTN + 3 * b + 2] = v; }
      F[o + H_AXES + 2] = s.ax[0]; F[o + H_AXES + 3] = s.ax[1];
    });
    F[F_STAGE] = 0;
    this.n.setFrame(F);
  }
  // n headset frames at this.fps; each() between frames (moves, presses)
  xr(n = 1, each) {
    let ran = 0;
    for (let i = 0; i < n; i++) {
      if (each) each(this.frames, this);
      this.time += 1000 / this.fps;
      this.writeFrame();
      this.n.tick();
      const t0 = process.hrtime.bigint();
      ran += this.n.xrFrame(this.time);
      this.timing.push(Number(process.hrtime.bigint() - t0) / 1e6);
      this.frames++;
      this.pullSound(1 / this.fps);
    }
    return ran;
  }
  pullSound(sec) {
    this.soundFrames += sec * 48000;
    const k = Math.floor(this.soundFrames);
    if (k <= 0) return;
    const a = this.n.audio(k);
    this.soundFrames -= k;
    if (a) this.sound.push(a);
  }
  // the eyes' layer (both eyes side by side) or the page's canvas, as a PNG file (rows flipped to the top)
  png(path, layer = true, crop) {
    const p = this.n.pixels(layer ? 1 : 0);
    if (!p) return false;
    let { width: w, height: h, data } = p;
    let x0 = 0, y0 = 0, cw = w, ch = h;
    if (crop) ({ x: x0, y: y0, w: cw, h: ch } = crop);
    const raw = Buffer.alloc((cw * 4 + 1) * ch);
    for (let y = 0; y < ch; y++) {
      raw[y * (cw * 4 + 1)] = 0;
      const sy = h - 1 - (y0 + y);
      data.copy(raw, y * (cw * 4 + 1) + 1, (sy * w + x0) * 4, (sy * w + x0 + cw) * 4);
      for (let x = 0; x < cw; x++) raw[y * (cw * 4 + 1) + 1 + x * 4 + 3] = 255;
    }
    const chunk = (type, body) => { const len = Buffer.alloc(4); len.writeUInt32BE(body.length); const tb = Buffer.concat([Buffer.from(type), body]); const c = Buffer.alloc(4); c.writeUInt32BE(crc32(tb) >>> 0); return Buffer.concat([len, tb, c]); };
    const ihdr = Buffer.alloc(13); ihdr.writeUInt32BE(cw, 0); ihdr.writeUInt32BE(ch, 4); ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
    writeFileSync(path, Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), chunk('IHDR', ihdr), chunk('IDAT', deflateSync(raw)), chunk('IEND', Buffer.alloc(0))]));
    return { w, h };
  }
  wav(path) {
    const total = this.sound.reduce((s, a) => s + a.length, 0);
    const buf = Buffer.alloc(44 + total * 2);
    buf.write('RIFF', 0); buf.writeUInt32LE(36 + total * 2, 4); buf.write('WAVE', 8); buf.write('fmt ', 12);
    buf.writeUInt32LE(16, 16); buf.writeUInt16LE(1, 20); buf.writeUInt16LE(2, 22); buf.writeUInt32LE(48000, 24); buf.writeUInt32LE(48000 * 4, 28); buf.writeUInt16LE(4, 32); buf.writeUInt16LE(16, 34);
    buf.write('data', 36); buf.writeUInt32LE(total * 2, 40);
    let o = 44, peak = 0, sumsq = 0;
    for (const a of this.sound) for (let i = 0; i < a.length; i++) { const v = Math.max(-1, Math.min(1, a[i])); peak = Math.max(peak, Math.abs(v)); sumsq += v * v; buf.writeInt16LE(Math.round(v * 32767), o); o += 2; }
    writeFileSync(path, buf);
    return { seconds: total / 2 / 48000, peak, rms: Math.sqrt(sumsq / Math.max(1, total)) };
  }
  shutdown() { this.n.shutdown(); }
}
