// Squash VR native shell: the Linux test build. A Node addon that runs the shell's core (the same files as the
// headset app) with the game's JavaScript in an isolate of its own: OpenGL ES 3 through EGL without a window (Mesa),
// a simulated headset the test script moves, the mixer pulled by the test (written to a WAV file), localStorage in a
// file. The test (linux/run.mjs) drives it frame by frame and reads the pictures back.
#include <node.h>
#include <node_buffer.h>
#include <uv.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include "../src/core/shell.h"
#include "../src/core/audio.h"
#include "../src/core/canvas.h"

using namespace shell;

namespace {

struct Fbo {
  GLuint fb = 0, color = 0, depth = 0;
  int w = 0, h = 0;
  void make(int nw, int nh) {
    if (fb && nw == w && nh == h) return;
    if (fb) { glDeleteFramebuffers(1, &fb); glDeleteRenderbuffers(1, &color); glDeleteRenderbuffers(1, &depth); }
    w = nw; h = nh;
    glGenFramebuffers(1, &fb);
    glGenRenderbuffers(1, &color);
    glGenRenderbuffers(1, &depth);
    glBindRenderbuffer(GL_RENDERBUFFER, color);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, w, h);
    glBindRenderbuffer(GL_RENDERBUFFER, depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
  }
};

struct State;
State* S = nullptr;

class SimXr : public XrHost {
 public:
  Runtime* rt = nullptr;
  Fbo fbo;
  int eyeW = 960, eyeH = 960;
  float rate_ = 90, fov = 0, scaleAsked = 0;
  std::vector<float> offered{ 72, 80, 90, 120, 144, 180 };
  std::vector<std::string> events;           // what the page asked of the headset (the test reads them)
  int haptics = 0;
  bool active = false;
  bool supported() override { return true; }
  void request() override {
    events.push_back("request");
    rt->post([this] { active = true; rt->xrEvent("started"); });
  }
  bool refSpace(const std::string& k) override { events.push_back("space " + k); return k == "local-floor" || k == "local" || k == "viewer"; }
  std::vector<float> rates() override { return offered; }
  float rate() override { return rate_; }
  bool setRate(float hz) override {
    events.push_back("rate " + std::to_string((int)hz));
    for (float r : offered) if (r == hz) { rate_ = hz; rt->post([this] { rt->xrEvent("framerate"); }); return true; }
    return false;
  }
  void layer(float scale, bool aa, int* w, int* h) override {
    scaleAsked = scale;
    events.push_back("layer " + std::to_string(scale) + (aa ? " aa" : ""));
    *w = (int)(eyeW * scale) * 2; *h = (int)(eyeH * scale);
    fbo.make(*w, *h);
  }
  void foveation(float level) override { fov = level; }
  float nativeScale() override { return 1; }
  void haptic(int, float, float) override { haptics++; }
  void end() override { events.push_back("end"); rt->post([this] { active = false; rt->xrEvent("end"); }); }
  unsigned layerFbo() override { return fbo.fb; }
};

class LinuxHost : public Host {
 public:
  std::string assets, storage;
  SimXr sim;
  Fbo flat;
  node::MultiIsolatePlatform* platform = nullptr;
  std::shared_ptr<node::ArrayBufferAllocator> allocator;
  std::mutex lm;
  std::vector<std::string> logs;
  std::map<v8::Isolate*, uv_loop_t*> loops;
  std::mutex loopM;
  bool quiet = false;
  // the sound: pulled by the test (manual), or by a thread of its own at the pace of a real output (realtime), kept
  // for the test to read
  bool realtime = false;
  std::thread audioTh;
  std::atomic<bool> audioStop{ false }, audioPaused{ false };
  std::mutex recM;
  std::vector<float> rec;
  void log(int level, const std::string& text) override {
    static const char* L[] = { "D", "I", "W", "E" };
    std::string line = std::string(L[level < 0 ? 0 : level > 3 ? 3 : level]) + " " + text;
    { std::lock_guard<std::mutex> g(lm); logs.push_back(line); }
    if (!quiet || level >= 2) fprintf(stderr, "[shell] %s\n", line.c_str());
  }
  std::string storageFile() override { return storage; }
  std::string userAgent() override { return "Mozilla/5.0 (X11; Linux x86_64) SquashVRShell/0.1 (linux-test) Quest"; }
  bool readAsset(const std::string& name, std::vector<uint8_t>& out) override {
    std::ifstream f(assets + "/" + name, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
  }
  XrHost* xr() override { return &sim; }
  unsigned defaultFbo() override { return flat.fb; }
  bool startAudio(AudioEngine* e, int* rate) override {
    *rate = 48000;
    if (!realtime) return false;
    if (!e || audioTh.joinable()) return true;
    audioTh = std::thread([this, e] {
      double t0 = nowMs();
      long done = 0;
      std::vector<float> buf;
      while (!audioStop) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        long due = (long)((nowMs() - t0) * 48.0) - done;
        if (due <= 0) continue;
        if (audioPaused) { done += due; continue; }
        buf.resize((size_t)due * 2);
        e->render(buf.data(), (int)due);
        done += due;
        std::lock_guard<std::mutex> g(recM);
        if (rec.size() < (size_t)48000 * 2 * 600) rec.insert(rec.end(), buf.begin(), buf.end());
      }
    });
    return true;
  }
  void pauseAudio(bool p) override { audioPaused = p; }
  void stopAudio() { audioStop = true; if (audioTh.joinable()) audioTh.join(); }
  v8::Isolate* newIsolate() override {
    auto* loop = new uv_loop_t;
    uv_loop_init(loop);
    v8::Isolate* iso = node::NewIsolate(allocator, loop, platform);
    std::lock_guard<std::mutex> g(loopM);
    loops[iso] = loop;
    return iso;
  }
  void disposeIsolate(v8::Isolate* iso) override {
    platform->UnregisterIsolate(iso);
    iso->Dispose();
    uv_loop_t* loop = nullptr;
    { std::lock_guard<std::mutex> g(loopM); loop = loops[iso]; loops.erase(iso); }
    if (loop) { uv_run(loop, UV_RUN_NOWAIT); uv_loop_close(loop); delete loop; }
  }
  void pump(v8::Isolate* iso) override { platform->FlushForegroundTasks(iso); }
};

struct State {
  LinuxHost host;
  EGLDisplay dpy = EGL_NO_DISPLAY;
  EGLContext ctx = EGL_NO_CONTEXT;
  v8::Isolate* iso = nullptr;
  Runtime* rt = nullptr;
};

// ---------------------------------------------------------------- helpers on Node's side
v8::Local<v8::String> nstr(v8::Isolate* iso, const std::string& s) { return v8::String::NewFromUtf8(iso, s.data(), v8::NewStringType::kNormal, (int)s.size()).ToLocalChecked(); }
std::string nget(v8::Isolate* iso, v8::Local<v8::Object> o, const char* k) {
  auto ctx = iso->GetCurrentContext();
  auto v = o->Get(ctx, nstr(iso, k)).ToLocalChecked();
  if (v->IsUndefined()) return "";
  v8::String::Utf8Value u(iso, v);
  return std::string(*u, u.length());
}
void fail(v8::Isolate* iso, const std::string& m) { iso->ThrowException(v8::Exception::Error(nstr(iso, m))); }

// enters the shell's isolate for the length of a call from the test
struct Enter {
  v8::Isolate::Scope is;
  v8::HandleScope hs;
  explicit Enter(v8::Isolate* i) : is(i), hs(i) {}
};

bool initEGL(State* s, std::string* err) {
  auto getPlatformDisplay = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
  if (getPlatformDisplay) s->dpy = getPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
  if (s->dpy == EGL_NO_DISPLAY) s->dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  EGLint maj = 0, min = 0;
  if (!eglInitialize(s->dpy, &maj, &min)) { *err = "eglInitialize failed"; return false; }
  eglBindAPI(EGL_OPENGL_ES_API);
  EGLint cfgAttr[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
  EGLConfig cfg = nullptr;
  EGLint n = 0;
  if (!eglChooseConfig(s->dpy, cfgAttr, &cfg, 1, &n) || n < 1) {
    EGLint any[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE };
    if (!eglChooseConfig(s->dpy, any, &cfg, 1, &n) || n < 1) { *err = "no EGL config"; return false; }
  }
  EGLint ctxAttr[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 0, EGL_NONE };
  s->ctx = eglCreateContext(s->dpy, cfg, EGL_NO_CONTEXT, ctxAttr);
  if (s->ctx == EGL_NO_CONTEXT) { *err = "eglCreateContext failed"; return false; }
  if (!eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, s->ctx)) { *err = "eglMakeCurrent failed"; return false; }
  return true;
}

// ---------------------------------------------------------------- the test's calls
// init({ prelude, workerPrelude, game, assets, storage, width, height, quiet })
void Init(const v8::FunctionCallbackInfo<v8::Value>& a) {
  v8::Isolate* niso = a.GetIsolate();
  if (S) { fail(niso, "already initialised"); return; }
  auto o = a[0].As<v8::Object>();
  auto nctx = niso->GetCurrentContext();
  S = new State();
  std::string err;
  if (!initEGL(S, &err)) { fail(niso, err); return; }
  S->host.assets = nget(niso, o, "assets");
  S->host.storage = nget(niso, o, "storage");
  S->host.quiet = nget(niso, o, "quiet") == "true";
  S->host.realtime = nget(niso, o, "audio") == "realtime";
  int w = atoi(nget(niso, o, "width").c_str()), h = atoi(nget(niso, o, "height").c_str());
  S->host.flat.make(w > 0 ? w : 1280, h > 0 ? h : 720);
  S->host.platform = node::GetMultiIsolatePlatform(node::GetCurrentEnvironment(nctx));
  S->host.allocator = node::ArrayBufferAllocator::Create();
  S->host.log(1, std::string("GL: ") + (const char*)glGetString(GL_RENDERER) + " / " + (const char*)glGetString(GL_VERSION));
  S->iso = node::NewIsolate(S->host.allocator, uv_default_loop(), S->host.platform);
  {
    Enter e(S->iso);
    S->rt = new Runtime(&S->host, S->iso);
    S->host.sim.rt = S->rt;
    std::vector<std::string> extras;
    auto iv = o->Get(nctx, nstr(niso, "init")).ToLocalChecked();
    if (iv->IsArray()) {
      auto arr = iv.As<v8::Array>();
      for (uint32_t i = 0; i < arr->Length(); i++) { v8::String::Utf8Value u(niso, arr->Get(nctx, i).ToLocalChecked()); extras.emplace_back(*u, u.length()); }
    }
    bool ok = S->rt->start(nget(niso, o, "prelude"), nget(niso, o, "workerPrelude"), nget(niso, o, "game"), extras);
    a.GetReturnValue().Set(ok);
  }
}
void Tick(const v8::FunctionCallbackInfo<v8::Value>&) { if (!S) return; Enter e(S->iso); S->rt->tick(); }
void Raf(const v8::FunctionCallbackInfo<v8::Value>& a) {
  if (!S) return;
  Enter e(S->iso);
  glBindFramebuffer(GL_FRAMEBUFFER, S->host.flat.fb);
  S->rt->raf(a[0].As<v8::Number>()->Value());
}
// setFrame(Float64Array): the head, the eyes and the hands for the next XR frame
void SetFrame(const v8::FunctionCallbackInfo<v8::Value>& a) {
  if (!S || !a[0]->IsFloat64Array()) return;
  auto arr = a[0].As<v8::Float64Array>();
  size_t n = std::min((size_t)F_SIZE, arr->Length());
  arr->CopyContents(S->rt->frame(), n * sizeof(double));
}
void XrFrame(const v8::FunctionCallbackInfo<v8::Value>& a) {
  if (!S) return;
  Enter e(S->iso);
  glBindFramebuffer(GL_FRAMEBUFFER, S->host.sim.fbo.fb);
  int n = S->rt->xrFrame(a[0].As<v8::Number>()->Value());
  glFlush();
  a.GetReturnValue().Set(n);
}
void AutoEnter(const v8::FunctionCallbackInfo<v8::Value>& a) { if (!S) return; Enter e(S->iso); a.GetReturnValue().Set(S->rt->autoEnter()); }
void Status(const v8::FunctionCallbackInfo<v8::Value>& a) { if (!S) return; std::string st; { Enter e(S->iso); st = S->rt->status(); } a.GetReturnValue().Set(nstr(a.GetIsolate(), st)); }
// evalGame(code): runs code in the game's page; the result as JSON (or { error })
void EvalGame(const v8::FunctionCallbackInfo<v8::Value>& a) {
  if (!S) return;
  v8::Isolate* niso = a.GetIsolate();
  std::string code;
  { v8::String::Utf8Value u(niso, a[0]); code = std::string(*u, u.length()); }
  std::string out;
  {
    Enter e(S->iso);
    v8::Isolate* iso = S->iso;
    auto ctx = S->rt->context.Get(iso);
    v8::Context::Scope cs(ctx);
    v8::TryCatch tc(iso);
    v8::ScriptOrigin origin(iso, v8str(iso, "test.js"));
    v8::Local<v8::Script> sc;
    v8::Local<v8::Value> r;
    if (v8::Script::Compile(ctx, v8str(iso, code), &origin).ToLocal(&sc) && sc->Run(ctx).ToLocal(&r)) {
      v8::Local<v8::String> js;
      if (r->IsUndefined()) out = "null";
      else if (v8::JSON::Stringify(ctx, r).ToLocal(&js)) out = str(iso, js);
      else out = "{\"error\":\"result not serialisable\"}";
    } else {
      std::string m = str(iso, tc.Exception());
      if (!tc.Message().IsEmpty()) m += " (line " + std::to_string(tc.Message()->GetLineNumber(ctx).FromMaybe(0)) + ")";
      v8::Local<v8::Value> stv;
      if (tc.StackTrace(ctx).ToLocal(&stv) && stv->IsString()) m += "\n" + str(iso, stv);
      std::string esc;
      for (char c : m) { if (c == '"' || c == '\\') esc += '\\'; if (c == '\n') { esc += "\\n"; continue; } if ((unsigned char)c < 32) continue; esc += c; }
      out = "{\"error\":\"" + esc + "\"}";
    }
    iso->PerformMicrotaskCheckpoint();
  }
  a.GetReturnValue().Set(nstr(niso, out));
}
// pixels(which): 0 the page's canvas, 1 the eyes' layer: { width, height, data } (RGBA, rows from the bottom)
void Pixels(const v8::FunctionCallbackInfo<v8::Value>& a) {
  if (!S) return;
  v8::Isolate* niso = a.GetIsolate();
  Fbo& f = a[0]->IsTrue() || (a[0]->IsNumber() && a[0].As<v8::Number>()->Value() == 1) ? S->host.sim.fbo : S->host.flat;
  if (!f.fb) return;
  std::vector<uint8_t> px((size_t)f.w * f.h * 4);
  glBindFramebuffer(GL_FRAMEBUFFER, f.fb);
  glPixelStorei(GL_PACK_ALIGNMENT, 4);
  glReadPixels(0, 0, f.w, f.h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
  auto ctx = niso->GetCurrentContext();
  auto o = v8::Object::New(niso);
  o->Set(ctx, nstr(niso, "width"), v8::Integer::New(niso, f.w)).Check();
  o->Set(ctx, nstr(niso, "height"), v8::Integer::New(niso, f.h)).Check();
  o->Set(ctx, nstr(niso, "data"), node::Buffer::Copy(niso, (const char*)px.data(), px.size()).ToLocalChecked()).Check();
  a.GetReturnValue().Set(o);
}
// audio(frames): the mixer's next frames, stereo interleaved (Float32Array); null before the page opened its AudioContext
void Audio(const v8::FunctionCallbackInfo<v8::Value>& a) {
  if (!S || !S->rt->audio) { a.GetReturnValue().SetNull(); return; }
  v8::Isolate* niso = a.GetIsolate();
  if (S->host.realtime) {        // what the output's thread played so far
    std::vector<float> r;
    { std::lock_guard<std::mutex> g(S->host.recM); r.swap(S->host.rec); }
    auto ab = v8::ArrayBuffer::New(niso, r.size() * sizeof(float));
    if (!r.empty()) memcpy(ab->GetBackingStore()->Data(), r.data(), r.size() * sizeof(float));
    a.GetReturnValue().Set(v8::Float32Array::New(ab, 0, r.size()));
    return;
  }
  int frames = (int)a[0].As<v8::Number>()->Value();
  auto ab = v8::ArrayBuffer::New(niso, (size_t)frames * 2 * sizeof(float));
  S->rt->audio->render(static_cast<float*>(ab->GetBackingStore()->Data()), frames);
  a.GetReturnValue().Set(v8::Float32Array::New(ab, 0, (size_t)frames * 2));
}
void Info(const v8::FunctionCallbackInfo<v8::Value>& a) {
  if (!S) return;
  v8::Isolate* niso = a.GetIsolate();
  auto ctx = niso->GetCurrentContext();
  auto o = v8::Object::New(niso);
  auto ev = v8::Array::New(niso, (int)S->host.sim.events.size());
  for (size_t i = 0; i < S->host.sim.events.size(); i++) ev->Set(ctx, (uint32_t)i, nstr(niso, S->host.sim.events[i])).Check();
  o->Set(ctx, nstr(niso, "xr"), ev).Check();
  o->Set(ctx, nstr(niso, "active"), v8::Boolean::New(niso, S->host.sim.active)).Check();
  o->Set(ctx, nstr(niso, "rate"), v8::Number::New(niso, S->host.sim.rate_)).Check();
  o->Set(ctx, nstr(niso, "foveation"), v8::Number::New(niso, S->host.sim.fov)).Check();
  o->Set(ctx, nstr(niso, "haptics"), v8::Integer::New(niso, S->host.sim.haptics)).Check();
  o->Set(ctx, nstr(niso, "errors"), v8::Integer::New(niso, S->rt->errors())).Check();
  o->Set(ctx, nstr(niso, "ok"), v8::Boolean::New(niso, S->rt->ok())).Check();
  o->Set(ctx, nstr(niso, "audioNodes"), v8::Integer::New(niso, S->rt->audio ? S->rt->audio->liveNodes() : -1)).Check();
  o->Set(ctx, nstr(niso, "audioTime"), v8::Number::New(niso, S->rt->audio ? S->rt->audio->time() : -1)).Check();
  o->Set(ctx, nstr(niso, "canvases"), v8::Integer::New(niso, (int)S->rt->canvas->items.size())).Check();
  o->Set(ctx, nstr(niso, "workers"), v8::Integer::New(niso, (int)S->rt->workers.size())).Check();
  v8::HeapStatistics hs;
  S->iso->GetHeapStatistics(&hs);
  o->Set(ctx, nstr(niso, "heapMB"), v8::Number::New(niso, hs.used_heap_size() / 1048576.0)).Check();
  a.GetReturnValue().Set(o);
}
void Logs(const v8::FunctionCallbackInfo<v8::Value>& a) {
  if (!S) return;
  v8::Isolate* niso = a.GetIsolate();
  std::vector<std::string> l;
  { std::lock_guard<std::mutex> g(S->host.lm); l.swap(S->host.logs); }
  auto arr = v8::Array::New(niso, (int)l.size());
  for (size_t i = 0; i < l.size(); i++) arr->Set(niso->GetCurrentContext(), (uint32_t)i, nstr(niso, l[i])).Check();
  a.GetReturnValue().Set(arr);
}
void Gc(const v8::FunctionCallbackInfo<v8::Value>&) {
  if (!S) return;
  Enter e(S->iso);
  S->iso->LowMemoryNotification();
}
void Shutdown(const v8::FunctionCallbackInfo<v8::Value>&) {
  if (!S) return;
  S->host.stopAudio();
  {
    Enter e(S->iso);
    delete S->rt;
    S->rt = nullptr;
  }
  S->host.platform->UnregisterIsolate(S->iso);
  S->iso->Dispose();
  eglMakeCurrent(S->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  eglDestroyContext(S->dpy, S->ctx);
  eglTerminate(S->dpy);
  delete S;
  S = nullptr;
}

void InitModule(v8::Local<v8::Object> exports) {
  NODE_SET_METHOD(exports, "init", Init);
  NODE_SET_METHOD(exports, "tick", Tick);
  NODE_SET_METHOD(exports, "raf", Raf);
  NODE_SET_METHOD(exports, "setFrame", SetFrame);
  NODE_SET_METHOD(exports, "xrFrame", XrFrame);
  NODE_SET_METHOD(exports, "autoEnter", AutoEnter);
  NODE_SET_METHOD(exports, "status", Status);
  NODE_SET_METHOD(exports, "evalGame", EvalGame);
  NODE_SET_METHOD(exports, "pixels", Pixels);
  NODE_SET_METHOD(exports, "audio", Audio);
  NODE_SET_METHOD(exports, "info", Info);
  NODE_SET_METHOD(exports, "logs", Logs);
  NODE_SET_METHOD(exports, "gc", Gc);
  NODE_SET_METHOD(exports, "shutdown", Shutdown);
}

}  // namespace

NODE_MODULE(NODE_GYP_MODULE_NAME, InitModule)
