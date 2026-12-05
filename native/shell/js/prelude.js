// Squash VR native shell: the browser the game expects, rebuilt on the shell's native functions (__n).
// The game's own code runs unchanged after this. Only what the game uses is here: the WebGL 2 calls it makes, the 2D
// canvas calls of its menus and wall boxes, its Web Audio graph, WebXR as the Quest Browser offers it, a worker,
// timers, localStorage and a few page elements. The native side calls back through __shell (end of the file).
(function (global) {
  'use strict';
  const N = global.__n;
  delete global.__n;

  // ---------------------------------------------------------------- basics
  global.window = global; global.self = global; global.top = global; global.parent = global; global.globalThis = global;
  global.devicePixelRatio = 1;
  const fmt = (a) => a.map((x) => {
    if (typeof x === 'string') return x;
    if (x instanceof Error) return x.stack || String(x);
    try { return JSON.stringify(x); } catch (e) { return String(x); }
  }).join(' ');
  global.console = {
    log: (...a) => N.log(1, fmt(a)), info: (...a) => N.log(1, fmt(a)), debug: (...a) => N.log(0, fmt(a)),
    warn: (...a) => N.log(2, fmt(a)), error: (...a) => N.log(3, fmt(a)), trace: (...a) => N.log(0, fmt(a)),
  };
  const report = (where, e) => N.log(3, `${where}: ${e && e.stack || e}`);

  // events, for objects that take listeners
  class Emitter {
    constructor() { this._ls = {}; }
    addEventListener(t, f) { if (typeof f === 'function') (this._ls[t] = this._ls[t] || []).push(f); }
    removeEventListener(t, f) { const L = this._ls[t]; if (L) { const i = L.indexOf(f); if (i >= 0) L.splice(i, 1); } }
    dispatchEvent(ev) {
      const L = (this._ls[ev.type] || []).slice(), on = this['on' + ev.type];
      if (!ev.target) ev.target = this;
      if (typeof on === 'function') try { on.call(this, ev); } catch (e) { report(`on${ev.type}`, e); }
      for (const f of L) try { f.call(this, ev); } catch (e) { report(ev.type, e); }
      return true;
    }
  }
  const winEv = new Emitter();
  global.addEventListener = (t, f) => winEv.addEventListener(t, f);
  global.removeEventListener = (t, f) => winEv.removeEventListener(t, f);
  global.dispatchEvent = (ev) => winEv.dispatchEvent(ev);

  // time
  global.performance = { now: () => N.now(), timeOrigin: Date.now() - N.now() };
  let timerId = 1;
  const timers = new Map();
  global.setTimeout = (fn, ms, ...args) => { const id = timerId++; timers.set(id, { fn, at: N.now() + Math.max(0, +ms || 0), args, every: 0 }); return id; };
  global.setInterval = (fn, ms, ...args) => { const id = timerId++; const p = Math.max(4, +ms || 0); timers.set(id, { fn, at: N.now() + p, args, every: p }); return id; };
  global.clearTimeout = global.clearInterval = (id) => { timers.delete(id); };
  global.queueMicrotask = (fn) => Promise.resolve().then(fn);
  function runTimers(now) {
    if (!timers.size) return;
    const due = [];
    for (const [id, t] of timers) if (t.at <= now) due.push([id, t]);
    due.sort((a, b) => a[1].at - b[1].at);
    for (const [id, t] of due) {
      if (!timers.has(id)) continue;
      if (t.every) t.at = now + t.every; else timers.delete(id);
      try { if (typeof t.fn === 'function') t.fn(...t.args); } catch (e) { report('timer', e); }
    }
  }
  let rafId = 1, rafs = [];
  global.requestAnimationFrame = (fn) => { const id = rafId++; rafs.push([id, fn]); return id; };
  global.cancelAnimationFrame = (id) => { rafs = rafs.filter((r) => r[0] !== id); };
  function runRaf(t) { const run = rafs; rafs = []; for (const [, fn] of run) try { fn(t); } catch (e) { report('requestAnimationFrame', e); } }

  global.atob = (s) => N.atob(String(s));
  global.btoa = (s) => N.btoa(String(s));

  // storage: kept by the shell in a file of the app's own
  global.localStorage = {
    getItem: (k) => { const v = N.storageGet(String(k)); return v === undefined ? null : v; },
    setItem: (k, v) => { N.storageSet(String(k), String(v)); },
    removeItem: (k) => { N.storageRemove(String(k)); },
    clear: () => { for (const k of N.storageKeys()) N.storageRemove(k); },
    key: (i) => N.storageKeys()[i] ?? null,
    get length() { return N.storageKeys().length; },
  };

  global.navigator = { userAgent: N.userAgent, language: 'en-US', languages: ['en-US'], hardwareConcurrency: 4, platform: 'Linux', getGamepads: () => [] };

  // ---------------------------------------------------------------- Blob, object URLs, the worker
  class Blob { constructor(parts, opts) { this._text = (parts || []).map((p) => (typeof p === 'string' ? p : p && p._text || '')).join(''); this.type = opts && opts.type || ''; this.size = this._text.length; }
    text() { return Promise.resolve(this._text); } }
  global.Blob = Blob;
  const blobs = new Map(); let blobN = 1;
  global.URL = class URL { constructor(u) { this.href = String(u); }
    static createObjectURL(b) { const u = `blob:shell/${blobN++}`; blobs.set(u, b); return u; }
    static revokeObjectURL(u) { blobs.delete(u); } };
  const workers = new Map();
  class Worker extends Emitter {
    constructor(url) {
      super(); const b = blobs.get(String(url));
      if (!b) throw new Error('Worker: only blob: URLs made from a Blob are supported here');
      this._id = N.workerNew(b._text); workers.set(this._id, this); this.onmessage = null; this.onerror = null;
    }
    postMessage(m) { if (this._id) N.workerPost(this._id, m); }
    terminate() { if (this._id) { N.workerTerminate(this._id); workers.delete(this._id); this._id = 0; } }
  }
  global.Worker = Worker;

  // ---------------------------------------------------------------- page elements
  class Style { setProperty() {} removeProperty() {} }
  class Element extends Emitter {
    constructor(tag, id) { super(); this.tagName = String(tag).toUpperCase(); this.id = id || ''; this.style = new Style(); this.dataset = {}; this.children = [];
      this.textContent = ''; this.innerHTML = ''; this.hidden = false; this.disabled = false; this.className = '';
      const cl = new Set(); this.classList = { add: (...c) => c.forEach((x) => cl.add(x)), remove: (...c) => c.forEach((x) => cl.delete(x)), contains: (c) => cl.has(c), toggle: (c, f) => { const on = f === undefined ? !cl.has(c) : !!f; if (on) cl.add(c); else cl.delete(c); return on; } }; }
    setAttribute(k, v) { this['_a_' + k] = String(v); } getAttribute(k) { return this['_a_' + k] ?? null; } removeAttribute(k) { delete this['_a_' + k]; }
    appendChild(c) { this.children.push(c); return c; } removeChild(c) { const i = this.children.indexOf(c); if (i >= 0) this.children.splice(i, 1); return c; }
    append(...c) { this.children.push(...c); } remove() {}
    querySelector() { return null; } querySelectorAll() { return []; }
    getBoundingClientRect() { return { x: 0, y: 0, left: 0, top: 0, width: this.clientWidth || 0, height: this.clientHeight || 0, right: this.clientWidth || 0, bottom: this.clientHeight || 0 }; }
    click() { if (!this.disabled) this.dispatchEvent({ type: 'click' }); }
    focus() {} blur() {} setPointerCapture() {} releasePointerCapture() {}
    get clientWidth() { return 0; } get clientHeight() { return 0; }
  }

  // ---------------------------------------------------------------- 2D canvas (PlutoVG, native)
  const NAMED = { white: '#ffffff', black: '#000000', red: '#ff0000', green: '#008000', blue: '#0000ff', yellow: '#ffff00', gray: '#808080', grey: '#808080',
    orange: '#ffa500', transparent: 'rgba(0,0,0,0)', silver: '#c0c0c0', gold: '#ffd700', lime: '#00ff00', cyan: '#00ffff', magenta: '#ff00ff', navy: '#000080' };
  const colorCache = new Map();
  function parseColor(s) {
    if (typeof s !== 'string') return s && s._grad ? s : [0, 0, 0, 1];
    let c = colorCache.get(s); if (c) return c;
    const t = (NAMED[s.trim().toLowerCase()] || s).trim();
    let m;
    if (t[0] === '#') {
      let h = t.slice(1); if (h.length === 3 || h.length === 4) h = h.split('').map((x) => x + x).join('');
      const v = parseInt(h, 16), a = h.length === 8 ? (v & 255) / 255 : 1, rgb = h.length === 8 ? v >>> 8 : v;
      c = [((rgb >> 16) & 255) / 255, ((rgb >> 8) & 255) / 255, (rgb & 255) / 255, a];
    } else if ((m = /^rgba?\(([^)]*)\)$/i.exec(t))) {
      const p = m[1].split(/[\s,\/]+/).filter(Boolean).map((x) => (x.endsWith('%') ? parseFloat(x) * 2.55 : parseFloat(x)));
      c = [p[0] / 255, p[1] / 255, p[2] / 255, p.length > 3 ? (m[1].includes('%') && /\/\s*[\d.]+%/.test(m[1]) ? p[3] / 255 : p[3]) : 1];
    } else if ((m = /^hsla?\(([^)]*)\)$/i.exec(t))) {
      const p = m[1].split(/[\s,\/]+/).filter(Boolean).map(parseFloat), h = ((p[0] % 360) + 360) % 360 / 360, sat = p[1] / 100, l = p[2] / 100;
      const q = l < 0.5 ? l * (1 + sat) : l + sat - l * sat, pp = 2 * l - q;
      const f = (tt) => { tt = (tt + 1) % 1; return tt < 1 / 6 ? pp + (q - pp) * 6 * tt : tt < 0.5 ? q : tt < 2 / 3 ? pp + (q - pp) * (2 / 3 - tt) * 6 : pp; };
      c = [f(h + 1 / 3), f(h), f(h - 1 / 3), p.length > 3 ? p[3] : 1];
    } else c = [0, 0, 0, 1];
    if (colorCache.size > 2000) colorCache.clear();
    colorCache.set(s, c); return c;
  }
  // fonts: the shell's Inter at weights 400 to 900 (the game asks for system-ui at 500 to 800)
  const WEIGHTS = [400, 500, 600, 700, 800, 900];
  const fontCache = new Map();
  function parseFont(f) {
    let r = fontCache.get(f); if (r) return r;
    const m = /(?:^|\s)(normal|bold|bolder|lighter|[1-9]00)?\s*([\d.]+)px/i.exec(f);
    let w = 400, size = 10;
    if (m) { size = parseFloat(m[2]); const ws = m[1] ? m[1].toLowerCase() : 'normal'; w = ws === 'bold' || ws === 'bolder' ? 700 : ws === 'normal' ? 400 : ws === 'lighter' ? 300 : +ws; }
    let face = 0, best = 1e9; WEIGHTS.forEach((x, i) => { const d = Math.abs(x - w); if (d < best) { best = d; face = i; } });
    r = { face, size }; fontCache.set(f, r); return r;
  }
  const CAP = { butt: 0, round: 1, square: 2 }, JOIN = { miter: 0, round: 1, bevel: 2 };
  class Gradient { constructor(kind, a) { this._grad = kind; this._a = a; this._stops = []; } addColorStop(o, c) { this._stops.push(o, ...parseColor(c)); } }
  class Ctx2D {
    constructor(canvas) {
      this.canvas = canvas; this._id = canvas._sid;
      this._s = { fillStyle: '#000000', strokeStyle: '#000000', lineWidth: 1, lineCap: 'butt', lineJoin: 'miter', miterLimit: 10, font: '10px sans-serif',
        textAlign: 'start', textBaseline: 'alphabetic', globalAlpha: 1, letterSpacing: '0px', dash: [], lineDashOffset: 0, globalCompositeOperation: 'source-over', imageSmoothingEnabled: true };
      this._stack = [];
    }
    get fillStyle() { return this._s.fillStyle; } set fillStyle(v) { this._s.fillStyle = v; }
    get strokeStyle() { return this._s.strokeStyle; } set strokeStyle(v) { this._s.strokeStyle = v; }
    get lineWidth() { return this._s.lineWidth; } set lineWidth(v) { if (v > 0 && isFinite(v)) this._s.lineWidth = +v; }
    get lineCap() { return this._s.lineCap; } set lineCap(v) { if (v in CAP) this._s.lineCap = v; }
    get lineJoin() { return this._s.lineJoin; } set lineJoin(v) { if (v in JOIN) this._s.lineJoin = v; }
    get miterLimit() { return this._s.miterLimit; } set miterLimit(v) { if (v > 0) this._s.miterLimit = +v; }
    get font() { return this._s.font; } set font(v) { this._s.font = String(v); }
    get textAlign() { return this._s.textAlign; } set textAlign(v) { this._s.textAlign = v; }
    get textBaseline() { return this._s.textBaseline; } set textBaseline(v) { this._s.textBaseline = v; }
    get globalAlpha() { return this._s.globalAlpha; } set globalAlpha(v) { if (v >= 0 && v <= 1) this._s.globalAlpha = +v; }
    get letterSpacing() { return this._s.letterSpacing; } set letterSpacing(v) { this._s.letterSpacing = String(v); }
    get lineDashOffset() { return this._s.lineDashOffset; } set lineDashOffset(v) { this._s.lineDashOffset = +v || 0; }
    get globalCompositeOperation() { return this._s.globalCompositeOperation; } set globalCompositeOperation(v) { this._s.globalCompositeOperation = v; }
    get imageSmoothingEnabled() { return this._s.imageSmoothingEnabled; } set imageSmoothingEnabled(v) { this._s.imageSmoothingEnabled = !!v; }
    setLineDash(a) { this._s.dash = Array.isArray(a) && a.every((x) => x >= 0 && isFinite(x)) ? (a.length % 2 ? a.concat(a) : a.slice()) : this._s.dash; }
    getLineDash() { return this._s.dash.slice(); }
    save() { this._stack.push(Object.assign({}, this._s)); N.c2dSave(this._id); }
    restore() { if (!this._stack.length) return; this._s = this._stack.pop(); N.c2dRestore(this._id); }
    translate(x, y) { N.c2dMatrix(this._id, 1, 1, 0, 0, 1, x, y); }
    scale(x, y) { N.c2dMatrix(this._id, 1, x, 0, 0, y, 0, 0); }
    rotate(a) { const c = Math.cos(a), s = Math.sin(a); N.c2dMatrix(this._id, 1, c, s, -s, c, 0, 0); }
    transform(a, b, c, d, e, f) { N.c2dMatrix(this._id, 1, a, b, c, d, e, f); }
    setTransform(a, b, c, d, e, f) { if (a && typeof a === 'object') ({ a, b, c, d, e, f } = a); N.c2dMatrix(this._id, 0, a, b, c, d, e, f); }
    resetTransform() { N.c2dMatrix(this._id, 0, 1, 0, 0, 1, 0, 0); }
    beginPath() { N.c2dPath(this._id, 0); }
    closePath() { N.c2dPath(this._id, 1); }
    moveTo(x, y) { N.c2dPath(this._id, 2, x, y); }
    lineTo(x, y) { N.c2dPath(this._id, 3, x, y); }
    quadraticCurveTo(a, b, x, y) { N.c2dPath(this._id, 4, a, b, x, y); }
    bezierCurveTo(a, b, c, d, x, y) { N.c2dPath(this._id, 5, a, b, c, d, x, y); }
    arc(x, y, r, a0, a1, ccw) { N.c2dPath(this._id, 6, x, y, r, a0, a1, ccw ? 1 : 0); }
    arcTo(x1, y1, x2, y2, r) { N.c2dPath(this._id, 7, x1, y1, x2, y2, r); }
    rect(x, y, w, h) { N.c2dPath(this._id, 8, x, y, w, h); }
    ellipse(x, y, rx, ry, rot, a0, a1, ccw) { N.c2dPath(this._id, 9, x, y, rx, ry, rot || 0, a0, a1, ccw ? 1 : 0); }
    roundRect(x, y, w, h, r) {
      let rr = Array.isArray(r) ? r : [r === undefined ? 0 : r]; rr = rr.map((v) => (typeof v === 'object' ? (v.x || 0) : +v || 0));
      const [tl, tr, br, bl] = rr.length === 1 ? [rr[0], rr[0], rr[0], rr[0]] : rr.length === 2 ? [rr[0], rr[1], rr[0], rr[1]] : rr.length === 3 ? [rr[0], rr[1], rr[2], rr[1]] : rr;
      this.moveTo(x + tl, y); this.arcTo(x + w, y, x + w, y + h, tr); this.arcTo(x + w, y + h, x, y + h, br); this.arcTo(x, y + h, x, y, bl); this.arcTo(x, y, x + w, y, tl); this.closePath();
    }
    _paint(style) {
      const c = parseColor(style), a = this._s.globalAlpha;
      if (c._grad) { N.c2dGradient(this._id, c._grad === 'linear' ? 0 : 1, c._a, c._stops, a); return null; }
      return c[3] * a;
    }
    fill(a, b) {
      const rule = (a === 'evenodd' || b === 'evenodd') ? 1 : 0, c = parseColor(this._s.fillStyle);
      if (c._grad) { this._paint(c); N.c2dFill(this._id, -1, 0, 0, 0, rule); } else N.c2dFill(this._id, c[0], c[1], c[2], c[3] * this._s.globalAlpha, rule);
    }
    _strokeParams() { const s = this._s; N.c2dStrokeStyle(this._id, s.lineWidth, CAP[s.lineCap], JOIN[s.lineJoin], s.miterLimit, s.dash, s.lineDashOffset); }
    stroke() {
      this._strokeParams(); const c = parseColor(this._s.strokeStyle);
      if (c._grad) { this._paint(c); N.c2dStroke(this._id, -1, 0, 0, 0); } else N.c2dStroke(this._id, c[0], c[1], c[2], c[3] * this._s.globalAlpha);
    }
    clip(a, b) { N.c2dClip(this._id, (a === 'evenodd' || b === 'evenodd') ? 1 : 0); }
    fillRect(x, y, w, h) { const c = parseColor(this._s.fillStyle); if (c._grad) { this._paint(c); N.c2dRect(this._id, 0, x, y, w, h, -1, 0, 0, 0); } else N.c2dRect(this._id, 0, x, y, w, h, c[0], c[1], c[2], c[3] * this._s.globalAlpha); }
    strokeRect(x, y, w, h) { this._strokeParams(); const c = parseColor(this._s.strokeStyle); N.c2dRect(this._id, 1, x, y, w, h, c[0], c[1], c[2], c[3] * this._s.globalAlpha); }
    clearRect(x, y, w, h) { N.c2dRect(this._id, 2, x, y, w, h, 0, 0, 0, 0); }
    _spacing() { const v = parseFloat(this._s.letterSpacing); return isFinite(v) ? v : 0; }
    measureText(t) {
      const f = parseFont(this._s.font), m = N.c2dMeasure(String(t), f.face, f.size, this._spacing());
      return { width: m[0], actualBoundingBoxLeft: 0, actualBoundingBoxRight: m[0], actualBoundingBoxAscent: m[1], actualBoundingBoxDescent: m[2], fontBoundingBoxAscent: m[1], fontBoundingBoxDescent: m[2], emHeightAscent: m[1], emHeightDescent: m[2] };
    }
    _text(kind, t, x, y, maxW) {
      t = String(t); if (!t) return;
      const f = parseFont(this._s.font), sp = this._spacing(), m = N.c2dMeasure(t, f.face, f.size, sp);
      let w = m[0], sx = 1;
      if (maxW !== undefined && maxW !== null && maxW >= 0 && w > maxW) { sx = w > 0 ? maxW / w : 1; w = maxW; }
      const al = this._s.textAlign, bl = this._s.textBaseline;
      if (al === 'center') x -= w / 2; else if (al === 'right' || al === 'end') x -= w;
      const asc = m[1], dsc = m[2];
      if (bl === 'top') y += asc; else if (bl === 'hanging') y += asc * 0.8; else if (bl === 'middle') y += (asc - dsc) / 2; else if (bl === 'bottom' || bl === 'ideographic') y -= dsc;
      const style = kind ? this._s.strokeStyle : this._s.fillStyle, c = parseColor(style);
      if (kind) this._strokeParams();
      if (c._grad) { this._paint(c); N.c2dText(this._id, kind, t, x, y, f.face, f.size, sp, sx, -1, 0, 0, 0); }
      else N.c2dText(this._id, kind, t, x, y, f.face, f.size, sp, sx, c[0], c[1], c[2], c[3] * this._s.globalAlpha);
    }
    fillText(t, x, y, maxW) { this._text(0, t, x, y, maxW); }
    strokeText(t, x, y, maxW) { this._text(1, t, x, y, maxW); }
    drawImage(img, ...a) {
      if (!img || !img._sid) return;
      let sx = 0, sy = 0, sw = img.width, sh = img.height, dx, dy, dw, dh;
      if (a.length === 2) [dx, dy] = a, dw = sw, dh = sh; else if (a.length === 4) [dx, dy, dw, dh] = a; else [sx, sy, sw, sh, dx, dy, dw, dh] = a;
      N.c2dImage(this._id, img._sid, sx, sy, sw, sh, dx, dy, dw, dh, this._s.globalAlpha);
    }
    createLinearGradient(x0, y0, x1, y1) { return new Gradient('linear', [x0, y0, x1, y1]); }
    createRadialGradient(x0, y0, r0, x1, y1, r1) { return new Gradient('radial', [x0, y0, r0, x1, y1, r1]); }
    getImageData(x, y, w, h) { return { width: w, height: h, data: N.c2dRead(this._id, x, y, w, h) }; }
    isPointInPath() { return false; }
  }

  // ---------------------------------------------------------------- WebGL 2 (GLES 3, native)
  const GLC = {
    DEPTH_BUFFER_BIT: 0x0100, STENCIL_BUFFER_BIT: 0x0400, COLOR_BUFFER_BIT: 0x4000, POINTS: 0, LINES: 1, LINE_LOOP: 2, LINE_STRIP: 3, TRIANGLES: 4, TRIANGLE_STRIP: 5, TRIANGLE_FAN: 6,
    ZERO: 0, ONE: 1, SRC_COLOR: 0x0300, ONE_MINUS_SRC_COLOR: 0x0301, SRC_ALPHA: 0x0302, ONE_MINUS_SRC_ALPHA: 0x0303, DST_ALPHA: 0x0304, ONE_MINUS_DST_ALPHA: 0x0305, DST_COLOR: 0x0306, ONE_MINUS_DST_COLOR: 0x0307, SRC_ALPHA_SATURATE: 0x0308,
    FUNC_ADD: 0x8006, FUNC_SUBTRACT: 0x800A, FUNC_REVERSE_SUBTRACT: 0x800B, MIN: 0x8007, MAX: 0x8008, CONSTANT_COLOR: 0x8001, ONE_MINUS_CONSTANT_COLOR: 0x8002, CONSTANT_ALPHA: 0x8003, ONE_MINUS_CONSTANT_ALPHA: 0x8004,
    ARRAY_BUFFER: 0x8892, ELEMENT_ARRAY_BUFFER: 0x8893, UNIFORM_BUFFER: 0x8A11, STREAM_DRAW: 0x88E0, STATIC_DRAW: 0x88E4, DYNAMIC_DRAW: 0x88E8,
    FRONT: 0x0404, BACK: 0x0405, FRONT_AND_BACK: 0x0408, CULL_FACE: 0x0B44, BLEND: 0x0BE2, DITHER: 0x0BD0, STENCIL_TEST: 0x0B90, DEPTH_TEST: 0x0B71, SCISSOR_TEST: 0x0C11,
    POLYGON_OFFSET_FILL: 0x8037, SAMPLE_ALPHA_TO_COVERAGE: 0x809E, SAMPLE_COVERAGE: 0x80A0, RASTERIZER_DISCARD: 0x8C89,
    NO_ERROR: 0, INVALID_ENUM: 0x0500, INVALID_VALUE: 0x0501, INVALID_OPERATION: 0x0502, OUT_OF_MEMORY: 0x0505, CW: 0x0900, CCW: 0x0901,
    NEVER: 0x0200, LESS: 0x0201, EQUAL: 0x0202, LEQUAL: 0x0203, GREATER: 0x0204, NOTEQUAL: 0x0205, GEQUAL: 0x0206, ALWAYS: 0x0207,
    BYTE: 0x1400, UNSIGNED_BYTE: 0x1401, SHORT: 0x1402, UNSIGNED_SHORT: 0x1403, INT: 0x1404, UNSIGNED_INT: 0x1405, FLOAT: 0x1406, HALF_FLOAT: 0x140B,
    DEPTH_COMPONENT: 0x1902, ALPHA: 0x1906, RGB: 0x1907, RGBA: 0x1908, LUMINANCE: 0x1909, LUMINANCE_ALPHA: 0x190A, RED: 0x1903, RG: 0x8227, R8: 0x8229, RG8: 0x822B, RGB8: 0x8051, RGBA8: 0x8058, SRGB8_ALPHA8: 0x8C43,
    DEPTH_COMPONENT16: 0x81A5, DEPTH_COMPONENT24: 0x81A6, DEPTH24_STENCIL8: 0x88F0, R16F: 0x822D, RGBA16F: 0x881A, R32F: 0x822E, RGBA32F: 0x8814,
    FRAGMENT_SHADER: 0x8B30, VERTEX_SHADER: 0x8B31, COMPILE_STATUS: 0x8B81, LINK_STATUS: 0x8B82, VALIDATE_STATUS: 0x8B83, DELETE_STATUS: 0x8B80, SHADER_TYPE: 0x8B4F,
    ACTIVE_UNIFORMS: 0x8B86, ACTIVE_ATTRIBUTES: 0x8B89, ATTACHED_SHADERS: 0x8B85, CURRENT_PROGRAM: 0x8B8D,
    NEAREST: 0x2600, LINEAR: 0x2601, NEAREST_MIPMAP_NEAREST: 0x2700, LINEAR_MIPMAP_NEAREST: 0x2701, NEAREST_MIPMAP_LINEAR: 0x2702, LINEAR_MIPMAP_LINEAR: 0x2703,
    TEXTURE_MAG_FILTER: 0x2800, TEXTURE_MIN_FILTER: 0x2801, TEXTURE_WRAP_S: 0x2802, TEXTURE_WRAP_T: 0x2803, TEXTURE_WRAP_R: 0x8072, TEXTURE_2D: 0x0DE1, TEXTURE_3D: 0x806F, TEXTURE_2D_ARRAY: 0x8C1A, TEXTURE_CUBE_MAP: 0x8513,
    TEXTURE_BASE_LEVEL: 0x813C, TEXTURE_MAX_LEVEL: 0x813D, REPEAT: 0x2901, CLAMP_TO_EDGE: 0x812F, MIRRORED_REPEAT: 0x8370, TEXTURE0: 0x84C0, ACTIVE_TEXTURE: 0x84E0,
    UNPACK_ALIGNMENT: 0x0CF5, PACK_ALIGNMENT: 0x0D05, UNPACK_FLIP_Y_WEBGL: 0x9240, UNPACK_PREMULTIPLY_ALPHA_WEBGL: 0x9241, UNPACK_COLORSPACE_CONVERSION_WEBGL: 0x9243,
    FRAMEBUFFER: 0x8D40, READ_FRAMEBUFFER: 0x8CA8, DRAW_FRAMEBUFFER: 0x8CA9, RENDERBUFFER: 0x8D41, COLOR_ATTACHMENT0: 0x8CE0, DEPTH_ATTACHMENT: 0x8D00, STENCIL_ATTACHMENT: 0x8D20, DEPTH_STENCIL_ATTACHMENT: 0x821A,
    FRAMEBUFFER_COMPLETE: 0x8CD5, MAX_TEXTURE_SIZE: 0x0D33, MAX_VERTEX_ATTRIBS: 0x8869, MAX_TEXTURE_IMAGE_UNITS: 0x8872, MAX_SAMPLES: 0x8D57, VIEWPORT: 0x0BA2,
    VENDOR: 0x1F00, RENDERER: 0x1F01, VERSION: 0x1F02, SHADING_LANGUAGE_VERSION: 0x8B8C, FLOAT_VEC2: 0x8B50, FLOAT_VEC3: 0x8B51, FLOAT_VEC4: 0x8B52, FLOAT_MAT4: 0x8B5C, SAMPLER_2D: 0x8B5E,
  };
  class GLObj { constructor(id) { this._id = id; } }
  class WebGLBuffer extends GLObj {} class WebGLTexture extends GLObj {} class WebGLProgram extends GLObj {} class WebGLShader extends GLObj {}
  class WebGLVertexArrayObject extends GLObj {} class WebGLFramebuffer extends GLObj {} class WebGLRenderbuffer extends GLObj {}
  class WebGLUniformLocation { constructor(id) { this._id = id; } }
  Object.assign(global, { WebGLBuffer, WebGLTexture, WebGLProgram, WebGLShader, WebGLVertexArrayObject, WebGLFramebuffer, WebGLRenderbuffer, WebGLUniformLocation });
  const id = (o) => (o ? o._id : 0);
  const f32 = (v) => (v instanceof Float32Array ? v : new Float32Array(v));
  const i32 = (v) => (v instanceof Int32Array ? v : new Int32Array(v));
  const ANISO = { TEXTURE_MAX_ANISOTROPY_EXT: 0x84FE, MAX_TEXTURE_MAX_ANISOTROPY_EXT: 0x84FF };
  class WebGL2RenderingContext {
    constructor(canvas, attrs) { this.canvas = canvas; this._attrs = Object.assign({ alpha: true, antialias: true, depth: true, stencil: false, premultipliedAlpha: true }, attrs || {}); this._premul = false; this._flipY = false; }
    getContextAttributes() { return Object.assign({}, this._attrs); }
    isContextLost() { return false; }
    makeXRCompatible() { return Promise.resolve(); }
    getExtension(name) {
      if (name === 'EXT_texture_filter_anisotropic' && N.glHasExt('GL_EXT_texture_filter_anisotropic')) return Object.assign({}, ANISO);
      if (name === 'EXT_color_buffer_float' && N.glHasExt('GL_EXT_color_buffer_float')) return {};
      if (name === 'OES_texture_float_linear' && N.glHasExt('GL_OES_texture_float_linear')) return {};
      return null;
    }
    getSupportedExtensions() { return N.glHasExt('GL_EXT_texture_filter_anisotropic') ? ['EXT_texture_filter_anisotropic'] : []; }
    get drawingBufferWidth() { return this.canvas.width; } get drawingBufferHeight() { return this.canvas.height; }
    getError() { return N.glGetError(); }
    getParameter(p) { return N.glGetParameter(p); }
    // buffers
    createBuffer() { return new WebGLBuffer(N.glCreate(0)); } deleteBuffer(b) { if (b) N.glDelete(0, b._id); }
    bindBuffer(t, b) { N.glBindBuffer(t, id(b)); }
    bufferData(t, d, u) { if (typeof d === 'number') N.glBufferData(t, d, null, u); else N.glBufferData(t, 0, d, u); }
    bufferSubData(t, off, d) { N.glBufferSubData(t, off, d); }
    // textures
    createTexture() { return new WebGLTexture(N.glCreate(1)); } deleteTexture(t) { if (t) N.glDelete(1, t._id); }
    bindTexture(t, x) { N.glBindTexture(t, id(x)); } activeTexture(u) { N.glActiveTexture(u); }
    texParameteri(t, p, v) { N.glTexParameteri(t, p, v); } texParameterf(t, p, v) { N.glTexParameterf(t, p, v); }
    generateMipmap(t) { N.glGenerateMipmap(t); }
    pixelStorei(p, v) { if (p === GLC.UNPACK_PREMULTIPLY_ALPHA_WEBGL) this._premul = !!v; else if (p === GLC.UNPACK_FLIP_Y_WEBGL) this._flipY = !!v; else if (p !== GLC.UNPACK_COLORSPACE_CONVERSION_WEBGL) N.glPixelStorei(p, v); }
    texImage2D(t, lvl, ifmt, a, b, c, d, e, f) {
      if (arguments.length === 6) {          // (target, level, internalformat, format, type, source)
        const src = c; if (src && src._sid) { N.glTexImageCanvas(t, lvl, ifmt, a, b, src._sid, this._premul ? 1 : 0, this._flipY ? 1 : 0); return; }
        throw new Error('texImage2D: only a canvas source is supported here');
      }
      N.glTexImage2D(t, lvl, ifmt, a, b, c, d, e, f || null);
    }
    texSubImage2D(t, lvl, x, y, a, b, c, d, e) {
      if (arguments.length === 7) { const src = c; if (src && src._sid) { N.glTexSubImageCanvas(t, lvl, x, y, src._sid, this._premul ? 1 : 0, this._flipY ? 1 : 0); return; } throw new Error('texSubImage2D: unsupported source'); }
      N.glTexSubImage2D(t, lvl, x, y, a, b, c, d, e || null);
    }
    // shaders and programs
    createShader(type) { return new WebGLShader(N.glCreateShader(type)); } deleteShader(s) { if (s) N.glDelete(2, s._id); }
    shaderSource(s, src) { N.glShaderSource(s._id, String(src)); } compileShader(s) { N.glCompileShader(s._id); }
    getShaderParameter(s, p) { return N.glGetShaderParameter(s._id, p); } getShaderInfoLog(s) { return N.glGetShaderInfoLog(s._id); }
    createProgram() { return new WebGLProgram(N.glCreate(3)); } deleteProgram(p) { if (p) N.glDelete(3, p._id); }
    attachShader(p, s) { N.glAttachShader(p._id, s._id); } detachShader(p, s) { N.glDetachShader(p._id, s._id); }
    bindAttribLocation(p, i, n) { N.glBindAttribLocation(p._id, i, String(n)); } linkProgram(p) { N.glLinkProgram(p._id); }
    getProgramParameter(p, x) { return N.glGetProgramParameter(p._id, x); } getProgramInfoLog(p) { return N.glGetProgramInfoLog(p._id); }
    useProgram(p) { N.glUseProgram(id(p)); } validateProgram() {}
    getUniformLocation(p, n) { const l = N.glGetUniformLocation(p._id, String(n)); return l < 0 ? null : new WebGLUniformLocation(l); }
    getAttribLocation(p, n) { return N.glGetAttribLocation(p._id, String(n)); }
    getActiveUniform(p, i) { const r = N.glGetActiveUniform(p._id, i); return r ? { name: r[0], size: r[1], type: r[2] } : null; }
    getActiveAttrib(p, i) { const r = N.glGetActiveAttrib(p._id, i); return r ? { name: r[0], size: r[1], type: r[2] } : null; }
    getUniformBlockIndex(p, n) { return N.glGetUniformBlockIndex(p._id, String(n)); }
    uniformBlockBinding(p, i, b) { N.glUniformBlockBinding(p._id, i, b); }
    // uniforms
    uniform1f(l, x) { if (l) N.glUniformF(l._id, 1, x, 0, 0, 0); } uniform2f(l, x, y) { if (l) N.glUniformF(l._id, 2, x, y, 0, 0); }
    uniform3f(l, x, y, z) { if (l) N.glUniformF(l._id, 3, x, y, z, 0); } uniform4f(l, x, y, z, w) { if (l) N.glUniformF(l._id, 4, x, y, z, w); }
    uniform1i(l, x) { if (l) N.glUniformI(l._id, 1, x, 0, 0, 0); } uniform2i(l, x, y) { if (l) N.glUniformI(l._id, 2, x, y, 0, 0); }
    uniform3i(l, x, y, z) { if (l) N.glUniformI(l._id, 3, x, y, z, 0); } uniform4i(l, x, y, z, w) { if (l) N.glUniformI(l._id, 4, x, y, z, w); }
    uniform1fv(l, v) { if (l) N.glUniformFv(l._id, 1, f32(v)); } uniform2fv(l, v) { if (l) N.glUniformFv(l._id, 2, f32(v)); }
    uniform3fv(l, v) { if (l) N.glUniformFv(l._id, 3, f32(v)); } uniform4fv(l, v) { if (l) N.glUniformFv(l._id, 4, f32(v)); }
    uniform1iv(l, v) { if (l) N.glUniformIv(l._id, 1, i32(v)); } uniform2iv(l, v) { if (l) N.glUniformIv(l._id, 2, i32(v)); }
    uniform3iv(l, v) { if (l) N.glUniformIv(l._id, 3, i32(v)); } uniform4iv(l, v) { if (l) N.glUniformIv(l._id, 4, i32(v)); }
    uniformMatrix2fv(l, tr, v) { if (l) N.glUniformMatrix(l._id, 2, tr ? 1 : 0, f32(v)); }
    uniformMatrix3fv(l, tr, v) { if (l) N.glUniformMatrix(l._id, 3, tr ? 1 : 0, f32(v)); }
    uniformMatrix4fv(l, tr, v) { if (l) N.glUniformMatrix(l._id, 4, tr ? 1 : 0, f32(v)); }
    // vertex arrays and attributes
    createVertexArray() { return new WebGLVertexArrayObject(N.glCreate(4)); } deleteVertexArray(v) { if (v) N.glDelete(4, v._id); }
    bindVertexArray(v) { N.glBindVertexArray(id(v)); }
    enableVertexAttribArray(i) { N.glVertexAttribArray(i, 1); } disableVertexAttribArray(i) { N.glVertexAttribArray(i, 0); }
    vertexAttribPointer(i, n, t, norm, stride, off) { N.glVertexAttribPointer(i, n, t, norm ? 1 : 0, stride, off, 0); }
    vertexAttribIPointer(i, n, t, stride, off) { N.glVertexAttribPointer(i, n, t, 0, stride, off, 1); }
    vertexAttribDivisor(i, d) { N.glVertexAttribDivisor(i, d); }
    vertexAttrib4f(i, x, y, z, w) { N.glVertexAttrib4f(i, x, y, z, w); }
    // drawing
    drawArrays(m, f, c) { N.glDrawArrays(m, f, c, 0); } drawArraysInstanced(m, f, c, n) { N.glDrawArrays(m, f, c, n); }
    drawElements(m, c, t, o) { N.glDrawElements(m, c, t, o, 0); } drawElementsInstanced(m, c, t, o, n) { N.glDrawElements(m, c, t, o, n); }
    // state
    enable(c) { N.glEnable(c, 1); } disable(c) { N.glEnable(c, 0); } isEnabled(c) { return N.glIsEnabled(c); }
    blendFunc(s, d) { N.glBlendFunc(s, d, s, d); } blendFuncSeparate(a, b, c, d) { N.glBlendFunc(a, b, c, d); }
    blendEquation(m) { N.glBlendEquation(m, m); } blendEquationSeparate(a, b) { N.glBlendEquation(a, b); } blendColor(r, g, b, a) { N.glBlendColor(r, g, b, a); }
    depthFunc(f) { N.glDepthFunc(f); } depthMask(m) { N.glDepthMask(m ? 1 : 0); } depthRange(n, f) { N.glDepthRange(n, f); }
    colorMask(r, g, b, a) { N.glColorMask(r ? 1 : 0, g ? 1 : 0, b ? 1 : 0, a ? 1 : 0); }
    cullFace(m) { N.glCullFace(m); } frontFace(m) { N.glFrontFace(m); } lineWidth(w) { N.glLineWidth(w); } polygonOffset(f, u) { N.glPolygonOffset(f, u); }
    viewport(x, y, w, h) { N.glViewport(x, y, w, h); } scissor(x, y, w, h) { N.glScissor(x, y, w, h); }
    clearColor(r, g, b, a) { N.glClearColor(r, g, b, a); } clearDepth(d) { N.glClearDepth(d); } clearStencil(s) { N.glClearStencil(s); } clear(m) { N.glClear(m); }
    stencilFunc() {} stencilOp() {} stencilMask() {} hint() {}
    finish() { N.glFinish(); } flush() { N.glFlush(); }
    // framebuffers: the XR layer's is the shell's own (id -1)
    createFramebuffer() { return new WebGLFramebuffer(N.glCreate(5)); } deleteFramebuffer(f) { if (f) N.glDelete(5, f._id); }
    bindFramebuffer(t, f) { N.glBindFramebuffer(t, id(f)); }
    framebufferTexture2D(t, a, tt, tex, l) { N.glFramebufferTexture2D(t, a, tt, id(tex), l); }
    createRenderbuffer() { return new WebGLRenderbuffer(N.glCreate(6)); } deleteRenderbuffer(r) { if (r) N.glDelete(6, r._id); }
    bindRenderbuffer(t, r) { N.glBindRenderbuffer(t, id(r)); } renderbufferStorage(t, f, w, h) { N.glRenderbufferStorage(t, 0, f, w, h); }
    renderbufferStorageMultisample(t, s, f, w, h) { N.glRenderbufferStorage(t, s, f, w, h); }
    framebufferRenderbuffer(t, a, rt, r) { N.glFramebufferRenderbuffer(t, a, rt, id(r)); }
    checkFramebufferStatus(t) { return N.glCheckFramebufferStatus(t); }
    readPixels(x, y, w, h, f, t, out) { N.glReadPixels(x, y, w, h, f, t, out); }
  }
  Object.assign(WebGL2RenderingContext.prototype, GLC); Object.assign(WebGL2RenderingContext, GLC);
  global.WebGL2RenderingContext = WebGL2RenderingContext;
  global.WebGLRenderingContext = class WebGLRenderingContext {};

  let mainGL = null;
  class HTMLCanvasElement extends Element {
    constructor(id) { super('canvas', id); this._w = 300; this._h = 150; this._sid = 0; this._ctx = null; }
    get width() { return this._w; } set width(v) { this._w = Math.max(0, v | 0); this._resize(); }
    get height() { return this._h; } set height(v) { this._h = Math.max(0, v | 0); this._resize(); }
    _resize() { if (this._sid) N.c2dResize(this._sid, this._w, this._h); }
    get clientWidth() { return this._cw || this._w; } get clientHeight() { return this._ch || this._h; }
    getContext(kind, attrs) {
      if (kind === '2d') { if (!this._sid) this._sid = N.c2dNew(this._w, this._h); return this._ctx || (this._ctx = new Ctx2D(this)); }
      if (kind === 'webgl2') { if (!mainGL) mainGL = new WebGL2RenderingContext(this, attrs); return mainGL.canvas === this ? mainGL : null; }
      return null;
    }
    toDataURL() { return this._sid ? 'data:image/png;base64,' + N.c2dPng(this._sid) : 'data:,'; }
  }
  global.HTMLCanvasElement = HTMLCanvasElement;

  // ---------------------------------------------------------------- the page: the elements the game looks up
  const view = new HTMLCanvasElement('view'); view._cw = 64; view._ch = 64; view.width = 64; view.height = 64;
  const els = { view, status: new Element('div', 'status'), enter: new Element('button', 'enter'), note: new Element('div', 'note'), rates: new Element('div', 'rates') };
  els.enter.disabled = true;
  const docEv = new Emitter();
  global.document = {
    getElementById: (k) => els[k] || null,
    createElement: (tag) => (String(tag).toLowerCase() === 'canvas' ? new HTMLCanvasElement('') : new Element(tag, '')),
    querySelector: (sel) => (sel === 'canvas' ? view : null), querySelectorAll: () => [],
    body: new Element('body', 'body'), documentElement: new Element('html', 'html'), head: new Element('head', 'head'),
    addEventListener: (t, f) => docEv.addEventListener(t, f), removeEventListener: (t, f) => docEv.removeEventListener(t, f),
    visibilityState: 'visible', hidden: false, readyState: 'complete', title: 'Squash VR',
  };
  global.ResizeObserver = class { observe() {} unobserve() {} disconnect() {} };

  // ---------------------------------------------------------------- Web Audio (the shell's mixer, native)
  const PARAMS = { gain: ['gain'], panner: ['positionX', 'positionY', 'positionZ', 'orientationX', 'orientationY', 'orientationZ'], biquad: ['frequency', 'Q', 'gain', 'detune'],
    osc: ['frequency', 'detune'], src: ['playbackRate', 'detune'], comp: ['threshold', 'knee', 'ratio', 'attack', 'release'], conv: [], listener: ['positionX', 'positionY', 'positionZ', 'forwardX', 'forwardY', 'forwardZ', 'upX', 'upY', 'upZ'] };
  const KIND = { gain: 1, panner: 2, biquad: 3, osc: 4, src: 5, comp: 6, conv: 7, listener: 8 };
  class AudioParam {
    constructor(node, i, v) { this._n = node; this._i = i; this._v = v; this.defaultValue = v; }
    get value() { return this._v; } set value(v) { v = +v; if (!isFinite(v)) return; this._v = v; N.auParam(this._n, this._i, 0, 0, v, 0); }
    setValueAtTime(v, t) { this._v = +v; N.auParam(this._n, this._i, 1, +t, +v, 0); return this; }
    linearRampToValueAtTime(v, t) { this._v = +v; N.auParam(this._n, this._i, 2, +t, +v, 0); return this; }
    exponentialRampToValueAtTime(v, t) { this._v = +v; N.auParam(this._n, this._i, 3, +t, +v, 0); return this; }
    setTargetAtTime(v, t, tc) { this._v = +v; N.auParam(this._n, this._i, 4, +t, +v, +tc); return this; }
    cancelScheduledValues(t) { N.auParam(this._n, this._i, 5, +t, 0, 0); return this; }
    cancelAndHoldAtTime(t) { N.auParam(this._n, this._i, 5, +t, 0, 0); return this; }
  }
  const DEF = { gain: [1], panner: [0, 0, 0, 1, 0, 0], biquad: [350, 1, 0, 0], osc: [440, 0], src: [1, 0], comp: [-24, 30, 12, 0.003, 0.25], listener: [0, 0, 0, 0, 0, -1, 0, 1, 0] };
  const liveSources = new Map();
  class AudioNode extends Emitter {
    constructor(ctx, kind) {
      super(); this.context = ctx; this._kind = kind; this._id = N.auNode(KIND[kind], this);
      (PARAMS[kind] || []).forEach((p, i) => { this[p] = new AudioParam(this._id, i, DEF[kind][i]); });
    }
    connect(dst) { if (dst && dst._id !== undefined) N.auConnect(this._id, dst._id); return dst; }
    disconnect(dst) { N.auDisconnect(this._id, dst ? dst._id : -1); }
  }
  class Scheduled extends AudioNode {
    start(when = 0, offset = 0, duration) { liveSources.set(this._id, this); N.auStart(this._id, +when || 0, +offset || 0, duration === undefined ? -1 : +duration); }
    stop(when = 0) { N.auStop(this._id, +when || 0); }
  }
  class GainNode extends AudioNode { constructor(c) { super(c, 'gain'); } }
  class BiquadFilterNode extends AudioNode {
    constructor(c) { super(c, 'biquad'); this._type = 'lowpass'; }
    get type() { return this._type; } set type(v) { const T = ['lowpass', 'highpass', 'bandpass', 'lowshelf', 'highshelf', 'peaking', 'notch', 'allpass']; const i = T.indexOf(v); if (i >= 0) { this._type = v; N.auSet(this._id, 0, i); } }
  }
  class OscillatorNode extends Scheduled {
    constructor(c) { super(c, 'osc'); this._type = 'sine'; }
    get type() { return this._type; } set type(v) { const T = ['sine', 'square', 'sawtooth', 'triangle']; const i = T.indexOf(v); if (i >= 0) { this._type = v; N.auSet(this._id, 0, i); } }
  }
  class AudioBufferSourceNode extends Scheduled {
    constructor(c) { super(c, 'src'); this._buf = null; this._loop = false; }
    get buffer() { return this._buf; } set buffer(b) { this._buf = b; N.auSet(this._id, 0, b ? b._id : 0); }
    get loop() { return this._loop; } set loop(v) { this._loop = !!v; N.auSet(this._id, 1, v ? 1 : 0); }
  }
  class ConvolverNode extends AudioNode {
    constructor(c) { super(c, 'conv'); this._buf = null; this.normalize = true; }
    get buffer() { return this._buf; } set buffer(b) { this._buf = b; N.auSet(this._id, 0, b ? b._id : 0); N.auSet(this._id, 1, this.normalize ? 1 : 0); }
  }
  class DynamicsCompressorNode extends AudioNode { constructor(c) { super(c, 'comp'); this.reduction = 0; } }
  class PannerNode extends AudioNode {
    constructor(c) { super(c, 'panner'); this._p = { panningModel: 'equalpower', distanceModel: 'inverse', refDistance: 1, maxDistance: 10000, rolloffFactor: 1, coneInnerAngle: 360, coneOuterAngle: 360, coneOuterGain: 0 }; }
    _set(k, v) { this._p[k] = v; const K = ['panningModel', 'distanceModel', 'refDistance', 'maxDistance', 'rolloffFactor', 'coneInnerAngle', 'coneOuterAngle', 'coneOuterGain'];
      const i = K.indexOf(k); N.auSet(this._id, i, k === 'panningModel' ? (v === 'HRTF' ? 1 : 0) : k === 'distanceModel' ? ['linear', 'inverse', 'exponential'].indexOf(v) : +v); }
    setPosition(x, y, z) { this.positionX.value = x; this.positionY.value = y; this.positionZ.value = z; }
    setOrientation(x, y, z) { this.orientationX.value = x; this.orientationY.value = y; this.orientationZ.value = z; }
  }
  for (const k of ['panningModel', 'distanceModel', 'refDistance', 'maxDistance', 'rolloffFactor', 'coneInnerAngle', 'coneOuterAngle', 'coneOuterGain'])
    Object.defineProperty(PannerNode.prototype, k, { get() { return this._p[k]; }, set(v) { this._set(k, v); } });
  class AudioBuffer {
    constructor(o, native) {
      if (native) { this._id = native.id; this._ch = native.ch; } else { const r = N.auBuffer(o.numberOfChannels || 1, o.length | 0, o.sampleRate); this._id = r.id; this._ch = r.ch; }
      this.numberOfChannels = this._ch.length; this.length = this._ch[0] ? this._ch[0].length : 0; this.sampleRate = native ? native.rate : o.sampleRate; this.duration = this.length / this.sampleRate;
      N.auKeep(this._id, this);
    }
    getChannelData(i) { return this._ch[i]; }
    copyToChannel(src, i, off = 0) { this._ch[i].set(src, off); }
    copyFromChannel(dst, i, off = 0) { dst.set(this._ch[i].subarray(off, off + dst.length)); }
  }
  const decodes = new Map(); let decodeN = 1;
  function decode(data, rate, ok, fail) {
    const bytes = data instanceof ArrayBuffer ? new Uint8Array(data) : new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
    return new Promise((resolve, reject) => {
      const k = decodeN++;
      decodes.set(k, { resolve: (b) => { if (ok) try { ok(b); } catch (e) { report('decodeAudioData', e); } resolve(b); }, reject: (e) => { if (fail) try { fail(e); } catch (x) { /* */ } reject(e); } });
      N.auDecode(bytes, rate || 0, k);
    });
  }
  class BaseAudioContext extends Emitter {
    createGain() { return new GainNode(this); } createBiquadFilter() { return new BiquadFilterNode(this); } createOscillator() { return new OscillatorNode(this); }
    createBufferSource() { return new AudioBufferSourceNode(this); } createConvolver() { return new ConvolverNode(this); } createDynamicsCompressor() { return new DynamicsCompressorNode(this); }
    createPanner() { return new PannerNode(this); }
    createBuffer(ch, len, rate) { return new AudioBuffer({ numberOfChannels: ch, length: len, sampleRate: rate }); }
    decodeAudioData(data, ok, fail) { return decode(data, this._decodeRate || 0, ok, fail); }
  }
  let theCtx = null;
  class AudioContext extends BaseAudioContext {
    constructor() {
      super(); if (theCtx) throw new Error('one AudioContext only in the shell');
      theCtx = this; this.sampleRate = N.auOpen(); this.state = 'running'; this.destination = { _id: 0, context: this, maxChannelCount: 2 };
      const L = this.listener = { _id: N.auNode(KIND.listener, null) };
      PARAMS.listener.forEach((p, i) => { L[p] = new AudioParam(L._id, i, DEF.listener[i]); });
      L.setPosition = (x, y, z) => { L.positionX.value = x; L.positionY.value = y; L.positionZ.value = z; };
      L.setOrientation = (x, y, z, ux, uy, uz) => { L.forwardX.value = x; L.forwardY.value = y; L.forwardZ.value = z; L.upX.value = ux; L.upY.value = uy; L.upZ.value = uz; };
      this.baseLatency = 0.01; this.outputLatency = 0.02;
    }
    get currentTime() { return N.auTime(); }
    resume() { this.state = 'running'; N.auPause(0); return Promise.resolve(); }
    suspend() { this.state = 'suspended'; N.auPause(1); return Promise.resolve(); }
    close() { this.state = 'closed'; N.auPause(1); return Promise.resolve(); }
  }
  class OfflineAudioContext extends BaseAudioContext {
    constructor(ch, len, rate) { super(); if (typeof ch === 'object') ({ numberOfChannels: ch, length: len, sampleRate: rate } = ch); this.sampleRate = rate; this._decodeRate = rate; this.length = len; }
    startRendering() { return Promise.reject(new Error('offline rendering is not supported here')); }
  }
  global.AudioContext = AudioContext; global.webkitAudioContext = AudioContext; global.OfflineAudioContext = OfflineAudioContext; global.AudioBuffer = AudioBuffer;

  // ---------------------------------------------------------------- WebXR, as the Quest Browser has it
  // Frame data: one Float64Array the shell fills each frame (layout below, shared with src/core/xr_layout.h).
  const F = N.xrFrameBuf();
  const L_HEAD = 1, L_VIEW0 = 9, L_VIEW1 = 32, L_HAND0 = 55, L_HAND1 = 97, L_STAGE = 139;
  function mat(p, q) {
    const [x, y, z, w] = q, m = new Float32Array(16);
    m[0] = 1 - 2 * (y * y + z * z); m[1] = 2 * (x * y + z * w); m[2] = 2 * (x * z - y * w);
    m[4] = 2 * (x * y - z * w); m[5] = 1 - 2 * (x * x + z * z); m[6] = 2 * (y * z + x * w);
    m[8] = 2 * (x * z + y * w); m[9] = 2 * (y * z - x * w); m[10] = 1 - 2 * (x * x + y * y);
    m[12] = p[0]; m[13] = p[1]; m[14] = p[2]; m[15] = 1; return m;
  }
  const qrot = (q, v) => { const [x, y, z, w] = q, ix = w * v[0] + y * v[2] - z * v[1], iy = w * v[1] + z * v[0] - x * v[2], iz = w * v[2] + x * v[1] - y * v[0], iw = -x * v[0] - y * v[1] - z * v[2];
    return [ix * w + iw * -x + iy * -z - iz * -y, iy * w + iw * -y + iz * -x - ix * -z, iz * w + iw * -z + ix * -y - iy * -x]; };
  class XRRigidTransform {
    constructor(p, q) { p = p || { x: 0, y: 0, z: 0 }; q = q || { x: 0, y: 0, z: 0, w: 1 };
      this.position = { x: p.x || 0, y: p.y || 0, z: p.z || 0, w: 1 }; this.orientation = { x: q.x || 0, y: q.y || 0, z: q.z || 0, w: q.w ?? 1 }; this._m = null; this._inv = null; }
    get matrix() { const p = this.position, o = this.orientation; return this._m || (this._m = mat([p.x, p.y, p.z], [o.x, o.y, o.z, o.w])); }
    get inverse() { if (this._inv) return this._inv; const o = this.orientation, qi = [-o.x, -o.y, -o.z, o.w], p = this.position, pi = qrot(qi, [-p.x, -p.y, -p.z]);
      const t = new XRRigidTransform({ x: pi[0], y: pi[1], z: pi[2] }, { x: qi[0], y: qi[1], z: qi[2], w: qi[3] }); t._inv = this; return (this._inv = t); }
  }
  global.XRRigidTransform = XRRigidTransform;
  const tf = (o) => new XRRigidTransform({ x: F[o], y: F[o + 1], z: F[o + 2] }, { x: F[o + 3], y: F[o + 4], z: F[o + 5], w: F[o + 6] });
  class XRSpace { constructor(kind, hand) { this._kind = kind; this._hand = hand; } }
  class XRReferenceSpace extends XRSpace {
    constructor(kind) { super(kind, -1); this._ev = new Emitter(); }
    addEventListener(t, f) { this._ev.addEventListener(t, f); } removeEventListener(t, f) { this._ev.removeEventListener(t, f); }
    getOffsetReferenceSpace() { return this; }
    get boundsGeometry() { if (this._kind !== 'bounded-floor' || !F[L_STAGE]) return []; const n = F[L_STAGE + 8] | 0, r = []; for (let i = 0; i < n; i++) r.push({ x: F[L_STAGE + 9 + 2 * i], y: 0, z: F[L_STAGE + 10 + 2 * i], w: 1 }); return r; }
  }
  const BTN = 7;
  class XRInputSource {
    constructor(hand) { this.handedness = hand ? 'right' : 'left'; this._o = hand ? L_HAND1 : L_HAND0; this.targetRayMode = 'tracked-pointer'; this.profiles = ['oculus-touch-v3', 'oculus-touch-v2', 'oculus-touch', 'generic-trigger-squeeze-thumbstick'];
      this.gripSpace = new XRSpace('grip', hand); this.targetRaySpace = new XRSpace('ray', hand);
      const hi = hand; this._hap = [{ type: 'vibration', pulse: (v, ms) => { N.xrHaptic(hi, Math.max(0, Math.min(1, +v || 0)), +ms || 0); return Promise.resolve(true); }, playEffect: () => Promise.resolve('complete') }];
      this._gp = null; this._gpAt = -1; }
    get gamepad() {
      if (this._gpAt !== frameN) {
        // (hand block: connected, grip valid, grip pose 7, aim valid, aim pose 7, then 7 buttons of pressed, touched, value, then 4 axes)
        const o = this._o + 17, a = this._o + 38, buttons = [];
        for (let i = 0; i < BTN; i++) buttons.push({ pressed: !!F[o + 3 * i], touched: !!F[o + 3 * i + 1], value: F[o + 3 * i + 2] });
        this._gp = { id: 'oculus-touch', index: -1, connected: true, mapping: 'xr-standard', timestamp: F[0], buttons, axes: [F[a], F[a + 1], F[a + 2], F[a + 3]], hapticActuators: this._hap, vibrationActuator: null };
        this._gpAt = frameN;
      }
      return this._gp;
    }
  }
  let frameN = 0;
  class XRFrame {
    constructor(session) { this.session = session; this.predictedDisplayTime = F[0]; }
    getViewerPose() {
      if (!F[L_HEAD]) return null;
      const views = [0, 1].map((e) => { const o = e ? L_VIEW1 : L_VIEW0; return { eye: e ? 'right' : 'left', transform: tf(o), projectionMatrix: new Float32Array(F.subarray(o + 7, o + 23)), recommendedViewportScale: 1, _e: e }; });
      return { transform: tf(L_HEAD + 1), views, emulatedPosition: false };
    }
    getPose(space) {
      if (!space) return null;
      if (space._kind === 'grip' || space._kind === 'ray') {
        const o = space._hand ? L_HAND1 : L_HAND0; if (!F[o]) return null;
        const k = space._kind === 'grip' ? o + 1 : o + 9; if (!F[k]) return null;
        return { transform: tf(k + 1), emulatedPosition: false };
      }
      if (space._kind === 'bounded-floor') return F[L_STAGE] ? { transform: tf(L_STAGE + 1), emulatedPosition: false } : null;
      return { transform: new XRRigidTransform(), emulatedPosition: false };
    }
  }
  class XRWebGLLayer {
    constructor(session, gl, opts) {
      opts = opts || {}; const r = N.xrLayer(+opts.framebufferScaleFactor || 1, opts.antialias === false ? 0 : 1);
      this.framebuffer = new WebGLFramebuffer(-1); this.framebufferWidth = r[0]; this.framebufferHeight = r[1]; this.antialias = opts.antialias !== false; this.ignoreDepthValues = false; this._fov = 0;
    }
    getViewport(view) { const w = this.framebufferWidth / 2; return { x: view._e ? w : 0, y: 0, width: w, height: this.framebufferHeight }; }
    get fixedFoveation() { return this._fov; } set fixedFoveation(v) { this._fov = Math.max(0, Math.min(1, +v || 0)); N.xrFoveation(this._fov); }
    static getNativeFramebufferScaleFactor() { return N.xrNativeScale(); }
  }
  global.XRWebGLLayer = XRWebGLLayer;
  let session = null;
  class XRSession extends Emitter {
    constructor() {
      super(); this.renderState = { baseLayer: null, depthNear: 0.1, depthFar: 1000, inlineVerticalFieldOfView: null }; this.inputSources = [new XRInputSource(0), new XRInputSource(1)];
      this.visibilityState = 'visible'; this.enabledFeatures = ['local', 'local-floor', 'bounded-floor']; this._cbs = []; this._cbN = 1; this._ended = false;
      this.supportedFrameRates = new Float32Array(N.xrRates()); this.environmentBlendMode = 'opaque'; this.interactionMode = 'world-space';
    }
    get frameRate() { return N.xrRate(); }
    updateRenderState(s) { Object.assign(this.renderState, s || {}); if (s && ('depthNear' in s || 'depthFar' in s)) N.xrDepth(+this.renderState.depthNear, +this.renderState.depthFar); }
    updateTargetFrameRate(r) { return N.xrSetRate(+r) ? Promise.resolve() : Promise.reject(Object.assign(new Error(`${r} Hz is not available`), { name: 'NotSupportedError' })); }
    requestReferenceSpace(kind) { return N.xrRefSpace(String(kind)) ? Promise.resolve(new XRReferenceSpace(kind)) : Promise.reject(Object.assign(new Error(`${kind} is not supported`), { name: 'NotSupportedError' })); }
    requestAnimationFrame(cb) { const id = this._cbN++; this._cbs.push([id, cb]); return id; }
    cancelAnimationFrame(id) { this._cbs = this._cbs.filter((c) => c[0] !== id); }
    end() { if (!this._ended) N.xrEnd(); return Promise.resolve(); }
  }
  let pendingSession = null;
  global.navigator.xr = Object.assign(new Emitter(), {
    isSessionSupported: (mode) => Promise.resolve(mode === 'immersive-vr' && N.xrSupported()),
    requestSession: (mode) => {
      if (mode !== 'immersive-vr') return Promise.reject(Object.assign(new Error('only immersive-vr'), { name: 'NotSupportedError' }));
      if (session || pendingSession) return Promise.reject(Object.assign(new Error('a session is already active'), { name: 'InvalidStateError' }));
      return new Promise((resolve, reject) => { pendingSession = { resolve, reject }; N.xrRequest(); });
    },
  });
  global.XRSession = XRSession; global.XRFrame = XRFrame; global.XRReferenceSpace = XRReferenceSpace; global.XRSpace = XRSpace;

  // ---------------------------------------------------------------- the shell's entry points into the page
  let entered = false;
  global.__shell = {
    tick(now) { runTimers(now); },
    raf(t) { runRaf(t); },
    xrFrame(t) {
      const s = session; if (!s || s._ended) return 0;
      frameN++; F[0] = t;
      const run = s._cbs; s._cbs = []; const fr = new XRFrame(s);
      for (const [, cb] of run) try { cb(t, fr); } catch (e) { report('XR frame', e); }
      return run.length;
    },
    hasXrCallbacks() { return !!(session && session._cbs.length); },
    // the tests' headset (linux/xrshim.js): a frame's data from their head and hands, the session they started
    testFrame(st) {
      const h = st.head;
      F.fill(0);
      F[L_HEAD] = 1; F.set([h.p.x, h.p.y, h.p.z, h.q.x, h.q.y, h.q.z, h.q.w], L_HEAD + 1);
      const lay = session && session.renderState.baseLayer, aspect = lay ? (lay.framebufferWidth / 2) / Math.max(1, lay.framebufferHeight) : 1;
      const t = 1 / Math.tan(0.8), n = 0.02, f = 40, P = [t / aspect, 0, 0, 0, 0, t, 0, 0, 0, 0, (f + n) / (n - f), -1, 0, 0, 2 * f * n / (n - f), 0];
      [L_VIEW0, L_VIEW1].forEach((o, i) => {
        const off = qrot([h.q.x, h.q.y, h.q.z, h.q.w], [i ? 0.032 : -0.032, 0, 0]);
        F.set([h.p.x + off[0], h.p.y + off[1], h.p.z + off[2], h.q.x, h.q.y, h.q.z, h.q.w], o); F.set(P, o + 7);
      });
      ['left', 'right'].forEach((k, i) => {
        const s = st.hands[k], o = i ? L_HAND1 : L_HAND0; if (!s) return;
        const pose = [s.p.x, s.p.y, s.p.z, s.q.x, s.q.y, s.q.z, s.q.w];
        F[o] = 1; F[o + 1] = 1; F.set(pose, o + 2); F[o + 9] = 1; F.set(pose, o + 10);
        (s.btn || []).forEach((b, j) => { if (j < BTN) { F[o + 17 + 3 * j] = b ? 1 : 0; F[o + 18 + 3 * j] = b ? 1 : 0; F[o + 19 + 3 * j] = typeof b === 'number' ? b : b ? 1 : 0; } });
        F[o + 40] = (s.ax || [0, 0])[0]; F[o + 41] = (s.ax || [0, 0])[1];
      });
    },
    session() { return session; },
    xrEvent(type, a) {
      if (type === 'started') { session = new XRSession(); const p = pendingSession; pendingSession = null; if (p) p.resolve(session); }
      else if (type === 'failed') { const p = pendingSession; pendingSession = null; if (p) p.reject(Object.assign(new Error(String(a || 'the headset refused the session')), { name: 'NotSupportedError' })); }
      else if (type === 'visibility' && session) { session.visibilityState = a; session.dispatchEvent({ type: 'visibilitychange', session }); }
      else if (type === 'framerate' && session) session.dispatchEvent({ type: 'frameratechange', session });
      else if (type === 'end' && session) { const s = session; s._ended = true; session = null; s.dispatchEvent({ type: 'end', session: s }); }
    },
    // the page's Enter VR button, pressed once it is enabled (the headset reported ready)
    autoEnter() { if (entered || els.enter.disabled) return false; entered = true; els.enter.click(); return true; },
    status() { return els.status.textContent; },
    workerMessage(wid, data) { const w = workers.get(wid); if (w) w.dispatchEvent({ type: 'message', data }); },
    workerError(wid, msg) { const w = workers.get(wid); if (w) w.dispatchEvent({ type: 'error', message: msg, error: new Error(msg) }); },
    audioEnded(nid) { const s = liveSources.get(nid); if (s) { liveSources.delete(nid); s.dispatchEvent({ type: 'ended' }); } },
    decoded(k, ok, a, ch, rate) { const d = decodes.get(k); if (!d) return; decodes.delete(k); if (ok) d.resolve(new AudioBuffer(null, { id: a, ch, rate })); else d.reject(Object.assign(new Error(String(a)), { name: 'EncodingError' })); },
    report,
  };
})(globalThis);
