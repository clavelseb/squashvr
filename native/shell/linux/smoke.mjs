// Squash VR native shell, Linux test build: the game started in the shell, VR entered on the simulated headset,
// a second of frames at 90 Hz; pictures of the front and the back wall; no errors.
//   node linux/smoke.mjs <the built page> [out dir]
import { Shell, qyaw } from './shell.mjs';
import { mkdirSync } from 'node:fs';
const [page, out = '.'] = process.argv.slice(2);
mkdirSync(out, { recursive: true });
const bad = [];
const s = new Shell({ page, quiet: true });
if (!s.ok) bad.push('the game did not start');
let n = 0;
while (n++ < 300 && s.eval("document.getElementById('enter').disabled")) { s.idle(1); await s.settle(5); }
const ready = s.n.status();
if (!s.n.autoEnter()) bad.push(`Enter VR never became available (${ready})`);
for (let i = 0; i < 40 && !s.info().active; i++) { s.idle(1); await s.settle(5); }
const ran = s.xr(90);
if (ran < 80) bad.push(`only ${ran} of 90 frames reached the game`);
const p1 = s.png(`${out}/front.png`);
s.st.head.q = qyaw(Math.PI); s.xr(3); s.png(`${out}/back.png`);
const px = s.n.pixels(1), d = px.data; let lit = 0;
for (let i = 0; i < d.length; i += 4 * 97) if (d[i] + d[i + 1] + d[i + 2] > 60) lit++;
if (lit < (d.length / 4 / 97) * 0.5) bad.push('the eyes\' picture is mostly black');
const info = s.info(), errs = s.logs().filter((l) => l[0] === 'E');
if (info.errors || errs.length) bad.push(`errors: ${errs.slice(0, 5).join(' | ')}`);
const t = s.timing.slice().sort((a, b) => a - b);
console.log(JSON.stringify({ status: ready, frames: ran, layer: p1, xr: info.xr, rate: info.rate, foveation: info.foveation, audioNodes: info.audioNodes,
  heapMB: +info.heapMB.toFixed(1), frameMs: { median: +t[t.length >> 1].toFixed(2), worst: +t[t.length - 1].toFixed(2) } }, null, 1));
console.log(bad.length ? `FAILED: ${bad.join('; ')}` : 'smoke test passed');
s.shutdown();
process.exit(bad.length ? 1 : 0);
