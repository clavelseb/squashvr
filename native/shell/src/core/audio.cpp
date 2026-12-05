// Squash VR native shell: the mixer (see audio.h) and the page's Web Audio natives.
#include "audio.h"
#include "shell.h"
#include <opus.h>
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>

namespace shell {

static const double PI = 3.14159265358979323846;

// ---------------------------------------------------------------- AudioParam: a value and its timeline
enum { P_SET = 1, P_LIN = 2, P_EXP = 3, P_TARGET = 4 };
struct Param {
  float value = 0;
  double startT = 0;
  float startV = 0;
  struct Ev { int type; double t; float v; double tc; bool begun; float v0; };
  std::vector<Ev> ev;
  void setNow(float v) { ev.clear(); value = startV = v; }
  void add(int type, double t, float v, double tc, double now) {
    if ((type == P_LIN || type == P_EXP) && ev.empty()) { startT = now; startV = value; }
    Ev e{ type, t, v, tc, false, 0 };
    auto it = std::upper_bound(ev.begin(), ev.end(), t, [](double x, const Ev& y) { return x < y.t; });
    ev.insert(it, e);
  }
  void cancel(double t) { ev.erase(std::remove_if(ev.begin(), ev.end(), [t](const Ev& e) { return e.t >= t; }), ev.end()); }
  // the value at time t (t only moves forward)
  float at(double t) {
    while (!ev.empty()) {
      Ev& e = ev[0];
      if (e.type == P_SET) {
        if (t < e.t) break;
        value = startV = e.v; startT = e.t; ev.erase(ev.begin()); continue;
      }
      if (e.type == P_LIN || e.type == P_EXP) {
        if (t >= e.t) { value = startV = e.v; startT = e.t; ev.erase(ev.begin()); continue; }
        double span = e.t - startT, f = span > 0 ? (t - startT) / span : 1;
        if (f < 0) f = 0;
        if (e.type == P_LIN) value = (float)(startV + (e.v - startV) * f);
        else if ((startV > 0 && e.v > 0) || (startV < 0 && e.v < 0)) value = (float)(startV * std::pow((double)e.v / startV, f));
        return value;
      }
      // P_TARGET
      if (t < e.t) break;
      if (!e.begun) { e.begun = true; e.v0 = value; }
      if (ev.size() > 1 && t >= ev[1].t) {
        double tt = ev[1].t;
        value = (float)(e.v + (e.v0 - e.v) * std::exp(-(tt - e.t) / std::max(1e-6, e.tc)));
        startV = value; startT = tt; ev.erase(ev.begin()); continue;
      }
      value = (float)(e.v + (e.v0 - e.v) * std::exp(-(t - e.t) / std::max(1e-6, e.tc)));
      return value;
    }
    return value;
  }
  bool constant() const { return ev.empty(); }
};

// ---------------------------------------------------------------- nodes
struct Node {
  int id = 0, kind = 0;
  bool jsRef = true;
  std::vector<Node*> in, out;
  std::vector<Param> p;
  float buf[2][BLOCK];
  bool silent = true;
  uint64_t q = ~0ull;
  virtual ~Node() {}
  virtual void process(AudioEngine& e, double t0) = 0;
  virtual bool busy() const { return false; }     // still has sound to make with no inputs (a playing source, a reverb tail)
  virtual void setProp(int, double, std::shared_ptr<AudioBuf>) {}
  virtual void start(double, double, double) {}
  virtual void stop(double) {}
  // the inputs, summed (silent ones skipped); false if all were silent
  bool mix(AudioEngine& e) {
    bool any = false;
    for (Node* n : in) {
      if (n->silent) continue;
      if (!any) { memcpy(buf, n->buf, sizeof buf); any = true; }
      else for (int c = 0; c < 2; c++) for (int i = 0; i < BLOCK; i++) buf[c][i] += n->buf[c][i];
    }
    return any;
  }
};

struct DestNode : Node {
  void process(AudioEngine& e, double) override { silent = !mix(e); }
};

struct GainNode : Node {
  GainNode() { p.resize(1); p[0].setNow(1); }
  void process(AudioEngine& e, double t0) override {
    if (!mix(e)) { silent = true; p[0].at(t0 + (BLOCK - 1) / (double)e.rate); return; }
    silent = false;
    if (p[0].constant()) {
      float g = p[0].value;
      if (g != 1) for (int c = 0; c < 2; c++) for (int i = 0; i < BLOCK; i++) buf[c][i] *= g;
      return;
    }
    for (int i = 0; i < BLOCK; i++) { float g = p[0].at(t0 + i / (double)e.rate); buf[0][i] *= g; buf[1][i] *= g; }
  }
};

struct BiquadNode : Node {
  int type = 0;     // lowpass highpass bandpass lowshelf highshelf peaking notch allpass
  double z[2][2] = { { 0, 0 }, { 0, 0 } };
  BiquadNode() { p.resize(4); p[0].setNow(350); p[1].setNow(1); p[2].setNow(0); p[3].setNow(0); }
  void setProp(int prop, double v, std::shared_ptr<AudioBuf>) override { if (prop == 0) type = (int)v; }
  void process(AudioEngine& e, double t0) override {
    double f = p[0].at(t0), Q = p[1].at(t0), G = p[2].at(t0), det = p[3].at(t0);
    if (!mix(e)) { silent = true; z[0][0] = z[0][1] = z[1][0] = z[1][1] = 0; return; }
    silent = false;
    double nyq = e.rate / 2.0, fr = std::min(std::max(f * std::pow(2.0, det / 1200), 1.0), nyq - 1) / nyq;
    double w0 = PI * fr, cw = std::cos(w0), sw = std::sin(w0), A = std::pow(10.0, G / 40);
    double b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0, alpha;
    switch (type) {
      case 0: case 1: {      // Web Audio's low/high pass: Q in dB
        double res = std::pow(10.0, Q / 20); alpha = sw / (2 * res);
        if (type == 0) { b0 = (1 - cw) / 2; b1 = 1 - cw; b2 = (1 - cw) / 2; }
        else { b0 = (1 + cw) / 2; b1 = -(1 + cw); b2 = (1 + cw) / 2; }
        a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; break;
      }
      case 2: alpha = sw / (2 * std::max(Q, 1e-4)); b0 = alpha; b1 = 0; b2 = -alpha; a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; break;
      case 3: case 4: {
        double S = 1, al = sw / 2 * std::sqrt((A + 1 / A) * (1 / S - 1) + 2), sa = 2 * std::sqrt(A) * al;
        if (type == 3) { b0 = A * ((A + 1) - (A - 1) * cw + sa); b1 = 2 * A * ((A - 1) - (A + 1) * cw); b2 = A * ((A + 1) - (A - 1) * cw - sa);
          a0 = (A + 1) + (A - 1) * cw + sa; a1 = -2 * ((A - 1) + (A + 1) * cw); a2 = (A + 1) + (A - 1) * cw - sa; }
        else { b0 = A * ((A + 1) + (A - 1) * cw + sa); b1 = -2 * A * ((A - 1) + (A + 1) * cw); b2 = A * ((A + 1) + (A - 1) * cw - sa);
          a0 = (A + 1) - (A - 1) * cw + sa; a1 = 2 * ((A - 1) - (A + 1) * cw); a2 = (A + 1) - (A - 1) * cw - sa; }
        break;
      }
      case 5: alpha = sw / (2 * std::max(Q, 1e-4)); b0 = 1 + alpha * A; b1 = -2 * cw; b2 = 1 - alpha * A; a0 = 1 + alpha / A; a1 = -2 * cw; a2 = 1 - alpha / A; break;
      case 6: alpha = sw / (2 * std::max(Q, 1e-4)); b0 = 1; b1 = -2 * cw; b2 = 1; a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; break;
      default: alpha = sw / (2 * std::max(Q, 1e-4)); b0 = 1 - alpha; b1 = -2 * cw; b2 = 1 + alpha; a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; break;
    }
    b0 /= a0; b1 /= a0; b2 /= a0; a1 /= a0; a2 /= a0;
    for (int c = 0; c < 2; c++) {
      double s1 = z[c][0], s2 = z[c][1];
      for (int i = 0; i < BLOCK; i++) {      // transposed direct form II
        double x = buf[c][i], y = b0 * x + s1;
        s1 = b1 * x - a1 * y + s2; s2 = b2 * x - a2 * y;
        buf[c][i] = (float)y;
      }
      z[c][0] = s1; z[c][1] = s2;
    }
  }
};

// a source: starts and stops on the sample; tells the page when it has ended
struct Scheduled : Node {
  double startAt = -1, stopAt = 1e30;
  bool started = false, ended = false, told = false;
  bool busy() const override { return startAt >= 0 && !ended; }
  void stop(double when) override { stopAt = when; }
};

struct OscNode : Scheduled {
  int type = 0;     // sine square sawtooth triangle
  double phase = 0;
  OscNode() { p.resize(2); p[0].setNow(440); p[1].setNow(0); }
  void setProp(int prop, double v, std::shared_ptr<AudioBuf>) override { if (prop == 0) type = (int)v; }
  void start(double when, double, double) override { if (startAt < 0) startAt = when; }
  void process(AudioEngine& e, double t0) override {
    silent = true;
    if (startAt < 0 || ended) return;
    double dt = 1.0 / e.rate;
    bool any = false;
    for (int i = 0; i < BLOCK; i++) {
      double t = t0 + i * dt;
      float f = p[0].at(t), det = p[1].at(t);
      if (t < startAt) { buf[0][i] = buf[1][i] = 0; continue; }
      if (t >= stopAt) { for (; i < BLOCK; i++) buf[0][i] = buf[1][i] = 0; ended = true; break; }
      double ph = phase - std::floor(phase), v;
      switch (type) {
        case 1: v = ph < 0.5 ? 1 : -1; break;
        case 2: v = 2 * ph - 1; break;
        case 3: v = ph < 0.25 ? 4 * ph : ph < 0.75 ? 2 - 4 * ph : 4 * ph - 4; break;
        default: v = std::sin(2 * PI * ph); break;
      }
      buf[0][i] = buf[1][i] = (float)v;
      any = true;
      phase += f * std::pow(2.0, det / 1200.0) * dt;
      if (phase > 1e6) phase -= std::floor(phase);
    }
    silent = !any;
  }
};

struct SrcNode : Scheduled {
  std::shared_ptr<AudioBuf> b;
  bool loop = false;
  double pos = 0, offset = 0, dur = -1, endPos = 0;
  SrcNode() { p.resize(2); p[0].setNow(1); p[1].setNow(0); }
  void setProp(int prop, double v, std::shared_ptr<AudioBuf> buf) override { if (prop == 0) b = buf; else if (prop == 1) loop = v != 0; }
  void start(double when, double off, double d) override { if (startAt < 0) { startAt = when; offset = std::max(0.0, off); dur = d; } }
  void process(AudioEngine& e, double t0) override {
    silent = true;
    if (startAt < 0 || ended) return;
    if (!b || !b->length()) { if (t0 >= startAt) ended = true; return; }
    double dt = 1.0 / e.rate, rate = p[0].at(t0) * std::pow(2.0, p[1].at(t0) / 1200.0), step = b->rate / e.rate * rate;
    size_t len = b->length();
    if (!started && t0 + BLOCK * dt > startAt) {
      started = true;
      pos = offset * b->rate;
      endPos = dur >= 0 ? std::min((double)len, pos + dur * b->rate) : (double)len;
    }
    const float* c0 = b->ch[0]->data();
    const float* c1 = b->ch.size() > 1 ? b->ch[1]->data() : c0;
    bool any = false;
    for (int i = 0; i < BLOCK; i++) {
      double t = t0 + i * dt;
      if (t < startAt || !started) { buf[0][i] = buf[1][i] = 0; continue; }
      if (t >= stopAt || pos >= endPos) {
        if (loop && t < stopAt && pos >= endPos) pos = dur >= 0 ? offset * b->rate : 0;
        else { for (; i < BLOCK; i++) buf[0][i] = buf[1][i] = 0; ended = true; break; }
      }
      size_t k = (size_t)pos;
      double fr = pos - k;
      size_t k2 = k + 1 < len ? k + 1 : k;
      buf[0][i] = (float)(c0[k] + (c0[k2] - c0[k]) * fr);
      buf[1][i] = (float)(c1[k] + (c1[k2] - c1[k]) * fr);
      pos += step;
      any = true;
    }
    silent = !any;
  }
};

// the listener's values (positions, the way it faces)
struct ListenerNode : Node {
  ListenerNode() { p.resize(9); float d[9] = { 0, 0, 0, 0, 0, -1, 0, 1, 0 }; for (int i = 0; i < 9; i++) p[i].setNow(d[i]); }
  void process(AudioEngine&, double) override {}
};

// a source in space: Web Audio's distance and cone gains; 'HRTF' as equal-power panning with the time difference
// between the ears and a duller far ear (no measured head responses here)
struct PannerNode : Node {
  int model = 0, distModel = 1;
  double refD = 1, maxD = 10000, rolloff = 1, coneIn = 360, coneOut = 360, coneOutGain = 0;
  float gL = 0, gR = 0, dly = 0, lpk = 1;      // last block's values (glided over the next)
  bool first = true;
  float hist[64] = { 0 };                      // the mono input's last samples, for the far ear's delay
  float lpz = 0;
  PannerNode() { p.resize(6); float d[6] = { 0, 0, 0, 1, 0, 0 }; for (int i = 0; i < 6; i++) p[i].setNow(d[i]); }
  void setProp(int prop, double v, std::shared_ptr<AudioBuf>) override {
    switch (prop) { case 0: model = (int)v; break; case 1: distModel = (int)v; break; case 2: refD = v; break; case 3: maxD = v; break;
      case 4: rolloff = v; break; case 5: coneIn = v; break; case 6: coneOut = v; break; case 7: coneOutGain = v; break; }
  }
  void process(AudioEngine& e, double t0) override;
};

void PannerNode::process(AudioEngine& e, double t0) {
  float sp[6];
  for (int i = 0; i < 6; i++) sp[i] = p[i].at(t0);
  Node* L = e.listener_;
  float lp[9] = { 0, 0, 0, 0, 0, -1, 0, 1, 0 };
  if (L) for (int i = 0; i < 9; i++) lp[i] = L->p[i].value;
  bool any = mix(e);
  if (!any) { silent = true; memset(hist, 0, sizeof hist); lpz = 0; return; }
  silent = false;
  // where the source is, seen from the listener
  double dx = sp[0] - lp[0], dy = sp[1] - lp[1], dz = sp[2] - lp[2], dist = std::sqrt(dx * dx + dy * dy + dz * dz);
  double fx = lp[3], fy = lp[4], fz = lp[5], ux = lp[6], uy = lp[7], uz = lp[8];
  double fl = std::sqrt(fx * fx + fy * fy + fz * fz); if (fl < 1e-9) { fx = 0; fy = 0; fz = -1; fl = 1; }
  fx /= fl; fy /= fl; fz /= fl;
  double rx = fy * uz - fz * uy, ry = fz * ux - fx * uz, rz = fx * uy - fy * ux, rl = std::sqrt(rx * rx + ry * ry + rz * rz);
  if (rl < 1e-9) { rx = 1; ry = 0; rz = 0; rl = 1; }
  rx /= rl; ry /= rl; rz /= rl;
  double az = 0;
  if (dist > 1e-6) {
    double x = (dx * rx + dy * ry + dz * rz), z = (dx * fx + dy * fy + dz * fz);
    az = std::atan2(x, z) * 180 / PI;          // 0 ahead, +90 to the right
  }
  double a = az;
  if (a > 90) a = 180 - a; else if (a < -90) a = -180 - a;
  double xp = (a + 90) / 180;
  // distance (Web Audio's models) and cone
  double g = 1, d = std::max(dist, refD);
  if (distModel == 0) { double dc = std::min(std::max(dist, refD), maxD); g = maxD > refD ? 1 - rolloff * (dc - refD) / (maxD - refD) : 1; }
  else if (distModel == 1) g = refD / (refD + rolloff * (d - refD));
  else g = std::pow(d / refD, -rolloff);
  if ((coneIn < 360 || coneOut < 360) && dist > 1e-6) {
    double ox = sp[3], oy = sp[4], oz = sp[5], ol = std::sqrt(ox * ox + oy * oy + oz * oz);
    if (ol > 1e-9) {
      double c = (-dx * ox - dy * oy - dz * oz) / (dist * ol), ang = std::acos(std::max(-1.0, std::min(1.0, c))) * 180 / PI;
      double inH = coneIn / 2, outH = coneOut / 2, cg;
      if (ang <= inH) cg = 1; else if (ang >= outH) cg = coneOutGain; else cg = 1 + (coneOutGain - 1) * (ang - inH) / (outH - inH);
      g *= cg;
    }
  }
  float nL = (float)(std::cos(xp * PI / 2) * g), nR = (float)(std::sin(xp * PI / 2) * g);
  float nD = 0, nK = 1;
  if (model == 1) {
    // a head between the ears: the far ear gets the sound ~11 dB quieter at the side (not silent, as with
    // equal-power panning), up to 0.65 ms later and duller; ahead, both ears as equal-power's centre
    double s = std::sin(az * PI / 180), k = std::fabs(s);
    float nearG = (float)(0.7071 * (1 + 0.35 * k) * g), farG = (float)(0.7071 * (1 - 0.6 * k) * g);
    nL = s > 0 ? farG : nearG;
    nR = s > 0 ? nearG : farG;
    nD = (float)(k * 0.00065 * e.rate);
    if (s < 0) nD = -nD;                        // > 0: the left ear is the far one (the source on the right)
    nK = (float)(1 - 0.75 * k);                 // the far ear's one-pole low-pass coefficient (1 = open)
  }
  if (first) { gL = nL; gR = nR; dly = nD; lpk = nK; first = false; }
  // mono in, glide the gains and delay over the block
  float mono[BLOCK];
  for (int i = 0; i < BLOCK; i++) mono[i] = 0.5f * (buf[0][i] + buf[1][i]);
  float hb[64 + BLOCK];
  memcpy(hb, hist, sizeof hist);
  memcpy(hb + 64, mono, sizeof mono);
  for (int i = 0; i < BLOCK; i++) {
    float f = (i + 1) / (float)BLOCK;
    float cl = gL + (nL - gL) * f, cr = gR + (nR - gR) * f, cd = dly + (nD - dly) * f, ck = lpk + (nK - lpk) * f;
    float near = mono[i];
    float dd = std::min(60.f, std::fabs(cd));
    int di = (int)dd; float fr = dd - di;
    int k = 64 + i - di;
    float far = hb[k] + (hb[k - 1 > 0 ? k - 1 : 0] - hb[k]) * fr;
    lpz += ck * (far - lpz);
    far = model == 1 ? lpz : near;
    if (model == 1 && cd > 0) { buf[0][i] = far * cl; buf[1][i] = near * cr; }        // the left ear is the far one
    else if (model == 1 && cd < 0) { buf[0][i] = near * cl; buf[1][i] = far * cr; }
    else { buf[0][i] = near * cl; buf[1][i] = near * cr; }
  }
  memcpy(hist, mono + BLOCK - 64, sizeof hist);
  gL = nL; gR = nR; dly = nD; lpk = nK;
}

// Web Audio's compressor curve (a soft knee, then the ratio), with its automatic make-up gain; attack and release
// as one-pole glides of the gain
struct CompNode : Node {
  double env = 1;
  CompNode() { p.resize(5); float d[5] = { -24, 30, 12, 0.003f, 0.25f }; for (int i = 0; i < 5; i++) p[i].setNow(d[i]); }
  double thrDb = 0, knee = 0, ratio = 0, k = 5, linThr = 1, kneeThr = 1, kneeThrDb = 0, yKneeDb = 0, slope = 1, makeup = 1;
  static double db(double x) { return 20 * std::log10(std::max(x, 1e-9)); }
  static double lin(double d) { return std::pow(10.0, d / 20); }
  double kneeCurve(double x, double kk) const { return x < linThr ? x : linThr + (1 - std::exp(-kk * (x - linThr))) / kk; }
  double sat(double x) const { return x < kneeThr ? kneeCurve(x, k) : lin(yKneeDb + slope * (db(x) - kneeThrDb)); }
  double slopeAt(double x, double kk) const {
    if (x < linThr) return 1;
    double x2 = x * 1.001, xd = db(x), x2d = db(x2), yd = db(kneeCurve(x, kk)), y2d = db(kneeCurve(x2, kk));
    return (y2d - yd) / (x2d - xd);
  }
  void curve(double t, double kn, double r) {
    if (t == thrDb && kn == knee && r == ratio) return;
    thrDb = t; knee = kn; ratio = r; linThr = lin(t); slope = 1 / std::max(1.0, r);
    double x = lin(t + kn), mn = 0.1, mx = 10000, kk = 5;
    for (int i = 0; i < 15; i++) { double s = slopeAt(x, kk); if (s < slope) mx = kk; else mn = kk; kk = std::sqrt(mn * mx); }
    k = kk; kneeThrDb = t + kn; kneeThr = lin(kneeThrDb); yKneeDb = db(kneeCurve(kneeThr, k));
    makeup = std::pow(1 / sat(1), 0.6);
  }
  void process(AudioEngine& e, double t0) override {
    double thr = p[0].at(t0), kn = p[1].at(t0), r = p[2].at(t0), att = std::max(1e-4, (double)p[3].at(t0)), rel = std::max(1e-3, (double)p[4].at(t0));
    if (!mix(e)) { silent = true; env = 1; return; }
    silent = false;
    curve(thr, kn, r);
    double ca = std::exp(-1.0 / (att * e.rate)), cr = std::exp(-1.0 / (rel * e.rate));
    for (int i = 0; i < BLOCK; i++) {
      double x = std::max(std::fabs(buf[0][i]), std::fabs(buf[1][i]));
      double want = x > 1e-6 ? sat(x) / x : 1;
      env = want < env ? want + (env - want) * ca : want + (env - want) * cr;
      float g = (float)(env * makeup);
      buf[0][i] *= g; buf[1][i] *= g;
    }
  }
};

// ---- the convolver (the court's echo): uniformly partitioned overlap-save in two stages, no latency.
// Stage A: the response's first 2048 samples, partitions of 128 (FFT 256), every block.
// Stage B: the rest, partitions of 2048 (FFT 4096), once every 16 blocks for the next 2048 samples.
using cpx = std::complex<float>;
static void fft(std::vector<cpx>& a, bool inv) {
  size_t n = a.size();
  for (size_t i = 1, j = 0; i < n; i++) {
    size_t bit = n >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) std::swap(a[i], a[j]);
  }
  for (size_t len = 2; len <= n; len <<= 1) {
    double ang = 2 * PI / len * (inv ? 1 : -1);
    cpx wl((float)std::cos(ang), (float)std::sin(ang));
    for (size_t i = 0; i < n; i += len) {
      cpx w(1);
      for (size_t j = 0; j < len / 2; j++) {
        cpx u = a[i + j], v = a[i + j + len / 2] * w;
        a[i + j] = u + v; a[i + j + len / 2] = u - v;
        w *= wl;
      }
    }
  }
  if (inv) for (auto& x : a) x /= (float)n;
}
struct Stage {
  int B = 0, N = 0, P = 0;                       // partition, FFT size, partitions
  std::vector<std::vector<cpx>> H, X;            // the response's partitions; the inputs' spectra (newest first)
  std::vector<float> prev;                       // the last input chunk
  int head = 0;
  void init(const float* h, size_t len, int b) {
    B = b; N = 2 * b; P = (int)((len + b - 1) / b);
    H.assign(P, std::vector<cpx>(N)); X.assign(P, std::vector<cpx>(N));
    prev.assign(B, 0); head = 0;
    for (int j = 0; j < P; j++) {
      std::vector<cpx>& hj = H[j];
      for (int i = 0; i < B && (size_t)(j * B + i) < len; i++) hj[i] = h[j * B + i];
      fft(hj, false);
    }
  }
  void clear() { for (auto& x : X) std::fill(x.begin(), x.end(), cpx(0)); std::fill(prev.begin(), prev.end(), 0.f); }
  // a new chunk of B inputs: out gets B outputs (the convolution of everything so far, at the chunk's samples)
  void push(const float* in, float* out) {
    head = (head + P - 1) % P;
    std::vector<cpx>& x = X[head];
    for (int i = 0; i < B; i++) { x[i] = prev[i]; x[B + i] = in[i]; }
    fft(x, false);
    memcpy(prev.data(), in, sizeof(float) * B);
    std::vector<cpx> y(N, cpx(0));
    for (int j = 0; j < P; j++) {
      const std::vector<cpx>& xs = X[(head + j) % P];
      const std::vector<cpx>& hs = H[j];
      for (int k = 0; k < N; k++) y[k] += xs[k] * hs[k];
    }
    fft(y, true);
    for (int i = 0; i < B; i++) out[i] = y[B + i].real();
  }
};
struct ConvNode : Node {
  std::shared_ptr<AudioBuf> ir;
  bool normalize = true;
  Stage a[2], b[2];
  bool hasB = false;
  std::vector<float> bin[2], bout[2];            // stage B: inputs being gathered, outputs being played
  int bpos = 0;
  long quiet = 0, tail = 0;
  void setProp(int prop, double v, std::shared_ptr<AudioBuf> buf) override {
    if (prop == 0) { ir = buf; build(); } else if (prop == 1) { normalize = v != 0; build(); }
  }
  void build() {
    if (!ir || !ir->length()) return;
    size_t len = ir->length();
    double scale = 1;
    if (normalize) {      // as Web Audio: by the response's RMS power, calibrated to -58 dB at 44.1 kHz
      double pw = 0; for (auto& c : ir->ch) for (float s : *c) pw += (double)s * s;
      pw = std::sqrt(pw / (ir->ch.size() * len));
      if (!(pw >= 0.000125) || std::isinf(pw)) pw = 0.000125;
      scale = 1 / pw * std::pow(10.0, -58 * 0.05) * 44100.0 / ir->rate;
    }
    const int HA = 2048;
    for (int c = 0; c < 2; c++) {
      const std::vector<float>& src = *ir->ch[std::min((size_t)c, ir->ch.size() - 1)];
      std::vector<float> h(src.size());
      for (size_t i = 0; i < src.size(); i++) h[i] = (float)(src[i] * scale);
      a[c].init(h.data(), std::min(len, (size_t)HA), BLOCK);
      hasB = len > (size_t)HA;
      if (hasB) b[c].init(h.data() + HA, len - HA, HA);
      bin[c].assign(HA, 0); bout[c].assign(HA, 0);
    }
    bpos = 0; tail = (long)(len / BLOCK) + 2; quiet = tail;
  }
  bool busy() const override { return quiet < tail; }
  void process(AudioEngine& e, double) override {
    bool any = mix(e);
    if (!ir) { silent = true; return; }
    if (any) quiet = 0; else if (++quiet > tail) { if (quiet == tail + 1) { for (int c = 0; c < 2; c++) { a[c].clear(); if (hasB) b[c].clear(); std::fill(bout[c].begin(), bout[c].end(), 0.f); } bpos = 0; } silent = true; return; }
    if (!any) memset(buf, 0, sizeof buf);
    for (int c = 0; c < 2; c++) {
      float outA[BLOCK];
      if (hasB && bpos == 0) {
        // the next 2048 outputs of stage B, from the inputs up to now (none of this block's are needed)
        b[c].push(bin[c].data(), bout[c].data());
      }
      a[c].push(buf[c], outA);
      if (hasB) {
        memcpy(bin[c].data() + bpos, buf[c], sizeof(float) * BLOCK);
        for (int i = 0; i < BLOCK; i++) outA[i] += bout[c][bpos + i];
      }
      memcpy(buf[c], outA, sizeof outA);
    }
    if (hasB) { bpos += BLOCK; if (bpos >= 2048) bpos = 0; }
    silent = false;
  }
};

// ---------------------------------------------------------------- the engine
AudioEngine::AudioEngine(int sampleRate) : rate(sampleRate) {
  dest_ = new DestNode();
  dest_->id = 0; dest_->kind = K_DEST;
  nodes_[0] = dest_;
  memset(out_, 0, sizeof out_);
}
AudioEngine::~AudioEngine() {
  for (auto& kv : nodes_) delete kv.second;
  for (auto& c : cmds_) if (c.fresh) delete c.fresh;
}

void AudioEngine::push(Cmd c) { std::lock_guard<std::mutex> l(cm_); cmds_.push_back(std::move(c)); }

int AudioEngine::newNode(int kind) {
  Node* n = nullptr;
  switch (kind) {
    case K_GAIN: n = new GainNode(); break;
    case K_PANNER: n = new PannerNode(); break;
    case K_BIQUAD: n = new BiquadNode(); break;
    case K_OSC: n = new OscNode(); break;
    case K_SRC: n = new SrcNode(); break;
    case K_COMP: n = new CompNode(); break;
    case K_CONV: n = new ConvNode(); break;
    case K_LISTENER: n = new ListenerNode(); break;
    default: return -1;
  }
  n->id = nextId_++;
  n->kind = kind;
  push({ 0, n->id, 0, 0, 0, 0, nullptr, n });
  return n->id;
}
void AudioEngine::connect(int a, int b) { push({ 1, a, b, 0, 0, 0, nullptr, nullptr }); }
void AudioEngine::disconnect(int a, int b) { push({ 2, a, b, 0, 0, 0, nullptr, nullptr }); }
void AudioEngine::param(int node, int idx, int op, double t, double v, double tc) { push({ 3, node, idx * 16 + op, t, v, tc, nullptr, nullptr }); }
void AudioEngine::set(int node, int prop, double v, std::shared_ptr<AudioBuf> buf) { push({ 4, node, prop, 0, v, 0, std::move(buf), nullptr }); }
void AudioEngine::start(int node, double when, double off, double dur) { push({ 5, node, 0, when, off, dur, nullptr, nullptr }); }
void AudioEngine::stop(int node, double when) { push({ 6, node, 0, when, 0, 0, nullptr, nullptr }); }
void AudioEngine::release(int node) { push({ 7, node, 0, 0, 0, 0, nullptr, nullptr }); }

void AudioEngine::apply(const Cmd& c) {
  if (c.op == 0) {
    nodes_[c.node] = c.fresh;
    if (c.fresh->kind == K_LISTENER) listener_ = c.fresh;
    nNodes_ = (int)nodes_.size();
    return;
  }
  auto it = nodes_.find(c.node);
  if (it == nodes_.end()) return;
  Node* n = it->second;
  double now = time_.load();
  switch (c.op) {
    case 1: {
      auto jt = nodes_.find(c.a);
      if (jt == nodes_.end()) break;
      Node* m = jt->second;
      if (std::find(m->in.begin(), m->in.end(), n) == m->in.end()) { m->in.push_back(n); n->out.push_back(m); }
      break;
    }
    case 2: {
      for (Node* m : std::vector<Node*>(n->out)) {
        if (c.a >= 0 && m->id != c.a) continue;
        m->in.erase(std::remove(m->in.begin(), m->in.end(), n), m->in.end());
        n->out.erase(std::remove(n->out.begin(), n->out.end(), m), n->out.end());
      }
      break;
    }
    case 3: {
      int idx = c.a / 16, op = c.a % 16;
      if (idx < 0 || idx >= (int)n->p.size()) break;
      Param& p = n->p[idx];
      if (op == 0) p.setNow((float)c.v);
      else if (op == 5) p.cancel(c.t);
      else p.add(op, std::max(c.t, 0.0), (float)c.v, c.w, now);
      break;
    }
    case 4: n->setProp(c.a, c.v, c.buf); break;
    case 5: n->start(c.t, c.v, c.w); break;
    case 6: n->stop(c.t); break;
    case 7: n->jsRef = false; break;
  }
}

void AudioEngine::pull(Node* n) {
  if (n->q == q_) return;
  n->q = q_;
  for (Node* m : n->in) pull(m);
  n->process(*this, (double)q_ * BLOCK / rate);
}

void AudioEngine::remove(Node* n) {
  for (Node* m : n->out) m->in.erase(std::remove(m->in.begin(), m->in.end(), n), m->in.end());
  for (Node* m : n->in) m->out.erase(std::remove(m->out.begin(), m->out.end(), n), m->out.end());
  nodes_.erase(n->id);
  if (n == listener_) listener_ = nullptr;
  delete n;
  nNodes_ = (int)nodes_.size();
}

// nodes the page has let go of, with nothing coming in and nothing left to play: gone
void AudioEngine::collect() {
  bool again = true;
  for (int pass = 0; again && pass < 8; pass++) {
    again = false;
    std::vector<Node*> dead;
    for (auto& kv : nodes_) {
      Node* n = kv.second;
      if (n == dest_ || n->jsRef || !n->in.empty() || n->busy()) continue;
      dead.push_back(n);
    }
    for (Node* n : dead) { remove(n); again = true; }
  }
}

void AudioEngine::block() {
  { std::lock_guard<std::mutex> l(cm_); work_.swap(cmds_); }
  for (auto& c : work_) apply(c);
  work_.clear();
  if (listener_) { double t0 = (double)q_ * BLOCK / rate; for (auto& p : listener_->p) p.at(t0); }
  pull(dest_);
  // sources that ended: no longer connected; the page is told
  std::vector<int> done;
  for (auto& kv : nodes_) {
    Node* n = kv.second;
    if (n->kind != K_OSC && n->kind != K_SRC) continue;
    auto* s = static_cast<Scheduled*>(n);
    if (s->ended && !s->told) {
      s->told = true;
      for (Node* m : s->out) m->in.erase(std::remove(m->in.begin(), m->in.end(), n), m->in.end());
      s->out.clear();
      done.push_back(n->id);
    }
  }
  if (!done.empty()) { std::lock_guard<std::mutex> l(em_); ended_.insert(ended_.end(), done.begin(), done.end()); }
  if (dest_->silent) memset(out_, 0, sizeof out_);
  else memcpy(out_, dest_->buf, sizeof out_);
  q_++;
  time_ = (double)q_ * BLOCK / rate;
  if ((q_ & 31) == 0) collect();
}

void AudioEngine::render(float* o, int frames) {
  for (int i = 0; i < frames; i++) {
    if (outPos_ >= BLOCK) { block(); outPos_ = 0; }
    float l = out_[0][outPos_], r = out_[1][outPos_];
    o[2 * i] = l > 1 ? 1 : l < -1 ? -1 : l;
    o[2 * i + 1] = r > 1 ? 1 : r < -1 ? -1 : r;
    outPos_++;
  }
}

void AudioEngine::deliver(Runtime* rt) {
  std::vector<int> e;
  { std::lock_guard<std::mutex> l(em_); e.swap(ended_); }
  if (e.empty()) return;
  v8::Isolate* iso = rt->isolate;
  auto ctx = iso->GetCurrentContext();
  auto sh = ctx->Global()->Get(ctx, v8str(iso, "__shell")).ToLocalChecked().As<v8::Object>();
  auto f = sh->Get(ctx, v8str(iso, "audioEnded")).ToLocalChecked().As<v8::Function>();
  for (int id : e) {
    v8::TryCatch tc(iso);
    v8::Local<v8::Value> argv[1] = { v8::Integer::New(iso, id) }, r;
    if (!f->Call(ctx, sh, 1, argv).ToLocal(&r)) rt->report("ended", tc);
  }
  iso->PerformMicrotaskCheckpoint();
}

// ---------------------------------------------------------------- Ogg Opus
std::shared_ptr<AudioBuf> decodeOggOpus(const uint8_t* d, size_t len, int rate, std::string* err) {
  if (rate != 8000 && rate != 12000 && rate != 16000 && rate != 24000 && rate != 48000) rate = 48000;
  std::vector<std::vector<uint8_t>> packets;
  std::vector<uint8_t> cur;
  int64_t lastGranule = -1;
  size_t i = 0;
  while (i + 27 <= len) {
    if (memcmp(d + i, "OggS", 4) != 0) { i++; continue; }
    int nseg = d[i + 26];
    if (i + 27 + nseg > len) break;
    int64_t gran = 0; memcpy(&gran, d + i + 6, 8);
    const uint8_t* seg = d + i + 27;
    size_t pos = i + 27 + nseg;
    for (int s = 0; s < nseg; s++) {
      int l = seg[s];
      if (pos + l > len) { *err = "truncated Ogg page"; return nullptr; }
      cur.insert(cur.end(), d + pos, d + pos + l);
      pos += l;
      if (l < 255) { packets.push_back(std::move(cur)); cur.clear(); }
    }
    if (gran >= 0) lastGranule = gran;
    i = pos;
  }
  if (packets.size() < 3 || packets[0].size() < 19 || memcmp(packets[0].data(), "OpusHead", 8) != 0) { *err = "not an Ogg Opus file"; return nullptr; }
  int ch = packets[0][9];
  int preSkip = packets[0][10] | (packets[0][11] << 8);
  if (ch < 1 || ch > 2) { *err = "unsupported channel count"; return nullptr; }
  int e = 0;
  OpusDecoder* dec = opus_decoder_create(rate, ch, &e);
  if (!dec || e != OPUS_OK) { *err = "opus decoder"; return nullptr; }
  std::vector<float> pcm;
  std::vector<float> tmp(5760 * ch);
  for (size_t k = 2; k < packets.size(); k++) {
    int n = opus_decode_float(dec, packets[k].data(), (opus_int32)packets[k].size(), tmp.data(), 5760, 0);
    if (n < 0) continue;
    pcm.insert(pcm.end(), tmp.begin(), tmp.begin() + n * ch);
  }
  opus_decoder_destroy(dec);
  double k = rate / 48000.0;
  size_t skip = (size_t)(preSkip * k);
  size_t frames = pcm.size() / ch;
  size_t total = lastGranule > 0 ? (size_t)((lastGranule - preSkip) * k) : frames - std::min(frames, skip);
  if (skip > frames) skip = frames;
  total = std::min(total, frames - skip);
  auto b = std::make_shared<AudioBuf>();
  b->rate = rate;
  for (int c = 0; c < ch; c++) {
    auto v = std::make_shared<std::vector<float>>(total);
    for (size_t f = 0; f < total; f++) (*v)[f] = pcm[(skip + f) * ch + c];
    b->ch.push_back(v);
  }
  return b;
}

// ---------------------------------------------------------------- the page's natives
#define RT Runtime* rt = Runtime::from(a.GetIsolate()); v8::Isolate* iso = a.GetIsolate(); (void)iso
#define ENG if (!rt->audio) return; AudioEngine& E = *rt->audio

struct Keep { Runtime* rt; int id; bool buffer; v8::Global<v8::Object> h; };
static void onGone(const v8::WeakCallbackInfo<Keep>& info) {
  Keep* k = info.GetParameter();
  k->h.Reset();
  if (k->rt->audio) {
    if (k->buffer) k->rt->audio->buffers.erase(k->id);
    else k->rt->audio->release(k->id);
  }
  delete k;
}
static void keep(Runtime* rt, v8::Isolate* iso, v8::Local<v8::Value> obj, int id, bool buffer) {
  if (!obj->IsObject()) return;
  auto* k = new Keep{ rt, id, buffer, {} };
  k->h.Reset(iso, obj.As<v8::Object>());
  k->h.SetWeak(k, onGone, v8::WeakCallbackType::kParameter);
}

static void auOpen(const Args& a) {
  RT;
  if (!rt->audio) {
    int sr = 48000;
    bool live = rt->host->startAudio(nullptr, &sr);    // the rate the output will run at
    rt->audio = std::make_unique<AudioEngine>(sr);
    if (live) rt->host->startAudio(rt->audio.get(), &sr);
  }
  a.GetReturnValue().Set(rt->audio->rate);
}
static void auTime(const Args& a) { RT; a.GetReturnValue().Set(rt->audio ? rt->audio->time() : 0.0); }
static void auPause(const Args& a) { RT; rt->host->pauseAudio(inum(a, 0) != 0); }
static void auNode(const Args& a) {
  RT; ENG;
  int id = E.newNode(inum(a, 0));
  keep(rt, iso, a[1], id, false);
  a.GetReturnValue().Set(id);
}
static void auConnect(const Args& a) { RT; ENG; E.connect(inum(a, 0), inum(a, 1)); }
static void auDisconnect(const Args& a) { RT; ENG; E.disconnect(inum(a, 0), inum(a, 1)); }
static void auParam(const Args& a) { RT; ENG; E.param(inum(a, 0), inum(a, 1), inum(a, 2), num(a, 3), num(a, 4), num(a, 5)); }
static void auSet(const Args& a) {
  RT; ENG;
  int node = inum(a, 0), prop = inum(a, 1);
  double v = num(a, 2);
  std::shared_ptr<AudioBuf> b;
  // a buffer source's or a convolver's buffer (prop 0): v is the buffer's id
  auto it = E.buffers.find((int)v);
  if (prop == 0 && it != E.buffers.end()) b = it->second;
  E.set(node, prop, v, b);
}
static void auStart(const Args& a) { RT; ENG; E.start(inum(a, 0), num(a, 1), num(a, 2), num(a, 3)); }
static void auStop(const Args& a) { RT; ENG; E.stop(inum(a, 0), num(a, 1)); }
static v8::Local<v8::Object> bufferObject(v8::Isolate* iso, int id, const std::shared_ptr<AudioBuf>& b) {
  auto ctx = iso->GetCurrentContext();
  auto o = v8::Object::New(iso);
  auto ch = v8::Array::New(iso, (int)b->ch.size());
  for (size_t c = 0; c < b->ch.size(); c++) ch->Set(ctx, (uint32_t)c, externalF32(iso, b->ch[c])).Check();
  o->Set(ctx, v8str(iso, "id"), v8::Integer::New(iso, id)).Check();
  o->Set(ctx, v8str(iso, "ch"), ch).Check();
  return o;
}
static void auBuffer(const Args& a) {
  RT; ENG;
  int nch = std::max(1, std::min(32, inum(a, 0))), len = std::max(0, inum(a, 1));
  auto b = std::make_shared<AudioBuf>();
  b->rate = num(a, 2) > 0 ? num(a, 2) : E.rate;
  for (int c = 0; c < nch; c++) b->ch.push_back(std::make_shared<std::vector<float>>(len, 0.f));
  int id = E.nextBuf++;
  E.buffers[id] = b;
  a.GetReturnValue().Set(bufferObject(iso, id, b));
}
static void auKeep(const Args& a) { RT; keep(rt, iso, a[1], inum(a, 0), true); }
static void auDecode(const Args& a) {
  RT;
  Bytes src = bytes(a[0]);
  auto data = std::make_shared<std::vector<uint8_t>>((uint8_t*)src.data, (uint8_t*)src.data + src.len);
  int rate = inum(a, 1), key = inum(a, 2);
  std::thread([rt, data, rate, key] {
    std::string err;
    double t0 = nowMs();
    auto b = decodeOggOpus(data->data(), data->size(), rate, &err);
    double ms = nowMs() - t0;
    rt->post([rt, b, err, key, ms] {
      v8::Isolate* iso = rt->isolate;
      auto ctx = iso->GetCurrentContext();
      auto sh = ctx->Global()->Get(ctx, v8str(iso, "__shell")).ToLocalChecked().As<v8::Object>();
      auto f = sh->Get(ctx, v8str(iso, "decoded")).ToLocalChecked().As<v8::Function>();
      v8::TryCatch tc(iso);
      v8::Local<v8::Value> r;
      if (b && rt->audio) {
        int id = rt->audio->nextBuf++;
        rt->audio->buffers[id] = b;
        auto o = bufferObject(iso, id, b);
        rt->host->log(1, "audio: decoded " + std::to_string(b->length()) + " samples at " + std::to_string((int)b->rate) + " Hz in " + std::to_string((int)ms) + " ms");
        v8::Local<v8::Value> argv[5] = { v8::Integer::New(iso, key), v8::True(iso), v8::Integer::New(iso, id),
                                         o->Get(ctx, v8str(iso, "ch")).ToLocalChecked(), v8::Number::New(iso, b->rate) };
        if (!f->Call(ctx, sh, 5, argv).ToLocal(&r)) rt->report("decodeAudioData", tc);
      } else {
        rt->host->log(2, "audio: decoding failed: " + err);
        v8::Local<v8::Value> argv[3] = { v8::Integer::New(iso, key), v8::False(iso), v8str(iso, err.empty() ? "decoding failed" : err) };
        if (!f->Call(ctx, sh, 3, argv).ToLocal(&r)) rt->report("decodeAudioData", tc);
      }
      iso->PerformMicrotaskCheckpoint();
    });
  }).detach();
}

void installAudio(v8::Isolate* iso, v8::Local<v8::Object> n) {
  setFn(iso, n, "auOpen", auOpen);
  setFn(iso, n, "auTime", auTime);
  setFn(iso, n, "auPause", auPause);
  setFn(iso, n, "auNode", auNode);
  setFn(iso, n, "auConnect", auConnect);
  setFn(iso, n, "auDisconnect", auDisconnect);
  setFn(iso, n, "auParam", auParam);
  setFn(iso, n, "auSet", auSet);
  setFn(iso, n, "auStart", auStart);
  setFn(iso, n, "auStop", auStop);
  setFn(iso, n, "auBuffer", auBuffer);
  setFn(iso, n, "auKeep", auKeep);
  setFn(iso, n, "auDecode", auDecode);
}

}  // namespace shell
