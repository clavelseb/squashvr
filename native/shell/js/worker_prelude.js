// Squash VR native shell: a worker's global (the game's feed solver runs in one): self, postMessage, onmessage,
// timers and console, on the shell's native functions (__n).
(function (global) {
  'use strict';
  const N = global.__n;
  delete global.__n;
  global.self = global;
  const fmt = (a) => a.map((x) => (typeof x === 'string' ? x : x instanceof Error ? (x.stack || String(x)) : (() => { try { return JSON.stringify(x); } catch (e) { return String(x); } })())).join(' ');
  global.console = { log: (...a) => N.log(1, fmt(a)), info: (...a) => N.log(1, fmt(a)), debug: (...a) => N.log(0, fmt(a)), warn: (...a) => N.log(2, fmt(a)), error: (...a) => N.log(3, fmt(a)) };
  global.performance = { now: () => N.now() };
  global.postMessage = (m) => N.postToMain(m);
  global.onmessage = null;
  let tid = 1; const timers = new Map();
  global.setTimeout = (fn, ms, ...a) => { const id = tid++; timers.set(id, { fn, at: N.now() + (+ms || 0), a }); return id; };
  global.clearTimeout = (id) => { timers.delete(id); };
  global.__shell = {
    message(data) {
      const f = global.onmessage;
      if (typeof f === 'function') try { f.call(global, { data }); } catch (e) { N.log(3, `worker: ${e && e.stack || e}`); }
    },
    tick(now) { for (const [id, t] of [...timers]) if (t.at <= now) { timers.delete(id); try { t.fn(...t.a); } catch (e) { N.log(3, `worker timer: ${e && e.stack || e}`); } } },
  };
})(globalThis);
