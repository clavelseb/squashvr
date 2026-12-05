// Squash VR native shell: the game's script, out of the built page (the page's one <script>), for the app's assets.
//   node game_js.mjs <the built page, e.g. squash-vr.html> <out: game.js>
import { readFileSync, writeFileSync } from 'node:fs';
const [page, out] = process.argv.slice(2);
const html = readFileSync(page, 'utf8');
const a = html.indexOf('<script>'), b = html.lastIndexOf('</script>');
if (a < 0 || b < a) { console.error('no <script> in', page); process.exit(1); }
const js = html.slice(a + 8, b);
writeFileSync(out, js);
const v = /VERSION\s*=\s*'([\d.]+)'/.exec(js);
console.log(`game: ${(js.length / 1024).toFixed(0)} KB of script${v ? `, version ${v[1]}` : ''}`);
