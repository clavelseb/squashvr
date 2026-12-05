// Squash VR native shell, Linux test build: the game's browser tests (test/*_e2e.mjs in the game's repository), run
// in the shell instead of Chromium. This stands in for the part of Playwright they use: a page that loads the built
// game, init scripts (the tests' headset becomes the shell's: linux/xrshim.js), evaluate() in the page (promises
// awaited while the shell's timers, frames and worker keep running), waits, clicks, and the page's errors.
// Load with:  node --require ./linux/pw-preload.cjs <the game>/test/menu_e2e.mjs
'use strict';
const fs = require('node:fs');
const path = require('node:path');
const { fileURLToPath } = require('node:url');
const { Shell, gameFromPage } = require('./shell.mjs');

const XRSHIM = fs.readFileSync(path.join(__dirname, 'xrshim.js'), 'utf8');
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const enc = `(v) => JSON.stringify(v, (k, x) => (x === undefined ? { __u: 1 } : typeof x === 'number' && !Number.isFinite(x) ? { __n: String(x) } : x))`;
const dec = (s) => (s === undefined || s === null ? undefined : JSON.parse(s, (k, x) => (x && typeof x === 'object' && x.__u === 1 && Object.keys(x).length === 1 ? undefined
  : x && typeof x === 'object' && typeof x.__n === 'string' && Object.keys(x).length === 1 ? Number(x.__n) : x)));

class Page {
  constructor() { this.init = []; this.ls = {}; this.sh = null; this.t0 = Date.now(); this.lastRaf = 0; this.stats = { evaluates: 0, waitMs: 0 }; }
  on(type, fn) { (this.ls[type] = this.ls[type] || []).push(fn); }
  emit(type, ev) { for (const f of this.ls[type] || []) try { f(ev); } catch (e) { /* the test's own */ } }
  async addInitScript(s, arg) {
    if (typeof s === 'function') this.init.push(`(${s})(${arg === undefined ? '' : JSON.stringify(arg)});`);
    else if (typeof s === 'string') this.init.push(s.includes('window.__xrStep') ? XRSHIM : s);
    else if (s && s.content) this.init.push(s.content);
    else if (s && s.path) this.init.push(fs.readFileSync(s.path, 'utf8'));
  }
  async goto(url) {
    const file = url.startsWith('file:') ? fileURLToPath(url) : url;
    const game = gameFromPage(fs.readFileSync(file, 'utf8'));
    if (!this.init.includes(XRSHIM)) this.init.unshift(XRSHIM);
    this.sh = new Shell({ game, init: this.init, quiet: true, audio: 'realtime' });
    process.once('exit', () => this.close());
    if (!this.sh.ok) this.emit('pageerror', new Error('the game did not start in the shell'));
    await this.pump(20);
  }
  flush() {
    for (const line of this.sh.logs()) {
      const lvl = line[0], text = line.slice(2);
      if (lvl === 'E') this.emit('pageerror', new Error(text));
      else this.emit('console', { type: () => (lvl === 'W' ? 'warning' : lvl === 'D' ? 'debug' : 'log'), text: () => text });
    }
  }
  // the shell's own loop for a while: timers, worker messages, the page's frames (no session: rAF at 60 Hz)
  async pump(ms) {
    const end = Date.now() + ms;
    do {
      this.sh.n.tick();
      const now = Date.now();
      if (now - this.lastRaf >= 16) { this.lastRaf = now; this.sh.n.raf(now - this.t0); }
      this.flush();
      this.sh.n.audio(0);              // (the sound played meanwhile: not kept)
      await sleep(2);
    } while (Date.now() < end);
  }
  async waitForTimeout(ms) { this.stats.waitMs += ms; await this.pump(ms); }
  async click(sel) {
    const m = /^#([\w-]+)$/.exec(sel);
    if (!m) throw new Error(`click: only #id selectors here (${sel})`);
    this.sh.eval(`document.getElementById(${JSON.stringify(m[1])}).click()`);
    await this.pump(30);
  }
  async evaluate(fn, arg) {
    this.stats.evaluates++;
    const call = typeof fn === 'function' ? `(${fn})(${arg === undefined ? '' : JSON.stringify(arg)})` : String(fn);
    this.sh.eval(`(() => { const r = globalThis.__pw = { done: false }; const enc = ${enc};
      try { Promise.resolve(${call}).then((v) => { r.done = true; try { r.v = enc(v); } catch (e) { r.e = 'result not serialisable: ' + e; } }, (e) => { r.done = true; r.e = String(e && e.stack || e); }); }
      catch (e) { r.done = true; r.e = String(e && e.stack || e); } })()`);
    this.flush();
    while (!this.sh.eval('globalThis.__pw.done')) await this.pump(4);
    const r = this.sh.eval('({ e: globalThis.__pw.e || null, v: globalThis.__pw.v === undefined ? null : globalThis.__pw.v })');
    this.flush();
    if (r.e) throw new Error(`page.evaluate: ${r.e}`);
    return dec(r.v);
  }
  close() { if (this.sh) { this.flush(); this.sh.shutdown(); this.sh = null; } }
}

class Context {
  constructor() { this.pages = []; }
  async route() {}
  async newPage() { const p = new Page(); this.pages.push(p); return p; }
  async close() { for (const p of this.pages) p.close(); }
}
class Browser {
  constructor() { this.ctxs = []; }
  async newContext() { const c = new Context(); this.ctxs.push(c); return c; }
  async newPage() { return (await this.newContext()).newPage(); }
  async close() { for (const c of this.ctxs) await c.close(); }
}
module.exports = { chromium: { launch: async () => new Browser() } };
