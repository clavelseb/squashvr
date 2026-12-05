// Squash VR native shell: the runtime. A V8 context with the page's natives, the prelude and the game; timers,
// workers, localStorage and the WebXR natives (the platform's XrHost does the headset's side).
#include "shell.h"
#include "audio.h"
#include "canvas.h"
#include <chrono>
#include <cstdio>
#include <cstring>

namespace shell {

double nowMs() {
  using namespace std::chrono;
  static const auto t0 = steady_clock::now();
  return duration<double, std::milli>(steady_clock::now() - t0).count();
}

// ---------------------------------------------------------------- helpers
std::string str(v8::Isolate* iso, v8::Local<v8::Value> v) {
  if (v.IsEmpty()) return "";
  v8::String::Utf8Value u(iso, v);
  return *u ? std::string(*u, u.length()) : std::string();
}
v8::Local<v8::String> v8str(v8::Isolate* iso, const std::string& s) {
  return v8::String::NewFromUtf8(iso, s.data(), v8::NewStringType::kNormal, (int)s.size()).ToLocalChecked();
}
Bytes bytes(v8::Local<v8::Value> v) {
  Bytes b;
  if (v.IsEmpty()) return b;
  if (v->IsArrayBufferView()) {
    auto av = v.As<v8::ArrayBufferView>();
    auto bs = av->Buffer()->GetBackingStore();
    b.data = static_cast<char*>(bs->Data()) + av->ByteOffset();
    b.len = av->ByteLength();
  } else if (v->IsArrayBuffer()) {
    auto bs = v.As<v8::ArrayBuffer>()->GetBackingStore();
    b.data = bs->Data();
    b.len = bs->ByteLength();
  }
  return b;
}
void setFn(v8::Isolate* iso, v8::Local<v8::Object> obj, const char* name, v8::FunctionCallback cb) {
  auto ctx = iso->GetCurrentContext();
  obj->Set(ctx, v8str(iso, name), v8::FunctionTemplate::New(iso, cb)->GetFunction(ctx).ToLocalChecked()).Check();
}
// a Float32Array over native memory the shell keeps (the mixer's buffers): alive while either side holds it
v8::Local<v8::Float32Array> externalF32(v8::Isolate* iso, std::shared_ptr<std::vector<float>> data) {
  auto* keep = new std::shared_ptr<std::vector<float>>(data);
  auto store = v8::ArrayBuffer::NewBackingStore(
      data->data(), data->size() * sizeof(float),
      [](void*, size_t, void* deleter_data) { delete static_cast<std::shared_ptr<std::vector<float>>*>(deleter_data); }, keep);
  auto ab = v8::ArrayBuffer::New(iso, std::move(store));
  return v8::Float32Array::New(ab, 0, data->size());
}
std::vector<uint8_t> serialize(v8::Isolate* iso, v8::Local<v8::Value> v, bool* ok) {
  v8::ValueSerializer s(iso);
  s.WriteHeader();
  std::vector<uint8_t> out;
  *ok = s.WriteValue(iso->GetCurrentContext(), v).FromMaybe(false);
  if (*ok) {
    auto r = s.Release();
    out.assign(r.first, r.first + r.second);
    free(r.first);
  }
  return out;
}
v8::MaybeLocal<v8::Value> deserialize(v8::Isolate* iso, const std::vector<uint8_t>& b) {
  v8::ValueDeserializer d(iso, b.data(), b.size());
  auto ctx = iso->GetCurrentContext();
  if (!d.ReadHeader(ctx).FromMaybe(false)) return {};
  return d.ReadValue(ctx);
}

static const char* B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

// ---------------------------------------------------------------- core natives
#define RT Runtime* rt = Runtime::from(a.GetIsolate()); (void)rt; v8::Isolate* iso = a.GetIsolate(); (void)iso
static void nLog(const Args& a) { RT; rt->host->log(inum(a, 0), str(iso, a[1])); }
static void nNow(const Args& a) { a.GetReturnValue().Set(nowMs()); }
static void nAtob(const Args& a) {
  RT;
  std::string s = str(iso, a[0]);
  static int8_t dec[256];
  static bool init = false;
  if (!init) { memset(dec, -1, sizeof dec); for (int i = 0; i < 64; i++) dec[(uint8_t)B64[i]] = (int8_t)i; init = true; }
  std::vector<uint8_t> out;
  out.reserve(s.size() * 3 / 4);
  uint32_t acc = 0;
  int n = 0;
  for (unsigned char c : s) {
    if (c == '=' ) break;
    int d = dec[c];
    if (d < 0) continue;            // whitespace and the like
    acc = (acc << 6) | (uint32_t)d;
    if (++n == 4) { out.push_back(acc >> 16); out.push_back((acc >> 8) & 255); out.push_back(acc & 255); acc = 0; n = 0; }
  }
  if (n == 2) out.push_back((acc >> 4) & 255);
  else if (n == 3) { out.push_back((acc >> 10) & 255); out.push_back((acc >> 2) & 255); }
  a.GetReturnValue().Set(v8::String::NewFromOneByte(iso, out.data(), v8::NewStringType::kNormal, (int)out.size()).ToLocalChecked());
}
static void nBtoa(const Args& a) {
  RT;
  auto s = a[0]->ToString(iso->GetCurrentContext()).ToLocalChecked();
  std::vector<uint8_t> in(s->Length());
  s->WriteOneByte(iso, in.data(), 0, (int)in.size());
  std::string out;
  for (size_t i = 0; i < in.size(); i += 3) {
    uint32_t v = in[i] << 16 | (i + 1 < in.size() ? in[i + 1] << 8 : 0) | (i + 2 < in.size() ? in[i + 2] : 0);
    out += B64[v >> 18]; out += B64[(v >> 12) & 63];
    out += i + 1 < in.size() ? B64[(v >> 6) & 63] : '=';
    out += i + 2 < in.size() ? B64[v & 63] : '=';
  }
  a.GetReturnValue().Set(v8str(iso, out));
}
static void nStorageGet(const Args& a) {
  RT;
  auto it = rt->storage.find(str(iso, a[0]));
  if (it != rt->storage.end()) a.GetReturnValue().Set(v8str(iso, it->second));
}
static void nStorageSet(const Args& a) { RT; rt->storage[str(iso, a[0])] = str(iso, a[1]); rt->saveStorage(); }
static void nStorageRemove(const Args& a) { RT; if (rt->storage.erase(str(iso, a[0]))) rt->saveStorage(); }
static void nStorageKeys(const Args& a) {
  RT;
  auto arr = v8::Array::New(iso, (int)rt->storage.size());
  int i = 0;
  for (auto& kv : rt->storage) arr->Set(iso->GetCurrentContext(), i++, v8str(iso, kv.first)).Check();
  a.GetReturnValue().Set(arr);
}
static void nWorkerNew(const Args& a) {
  RT;
  int id = rt->nextWorker++;
  rt->workers[id] = std::make_unique<Worker>(rt, id, str(iso, a[0]));
  a.GetReturnValue().Set(id);
}
static void nWorkerPost(const Args& a) {
  RT;
  auto it = rt->workers.find(inum(a, 0));
  if (it == rt->workers.end()) return;
  bool ok = false;
  auto msg = serialize(iso, a[1], &ok);
  if (!ok) { iso->ThrowException(v8::Exception::Error(v8str(iso, "postMessage: this value cannot be cloned"))); return; }
  it->second->post(std::move(msg));
}
static void nWorkerTerminate(const Args& a) { RT; rt->workers.erase(inum(a, 0)); }

// ---- WebXR natives
static void nXrFrameBuf(const Args& a) {
  RT;
  auto store = v8::ArrayBuffer::NewBackingStore(rt->frame(), sizeof(double) * F_SIZE, [](void*, size_t, void*) {}, nullptr);
  auto ab = v8::ArrayBuffer::New(iso, std::move(store));
  a.GetReturnValue().Set(v8::Float64Array::New(ab, 0, F_SIZE));
}
static void nXrSupported(const Args& a) { RT; a.GetReturnValue().Set(rt->host->xr() && rt->host->xr()->supported()); }
static void nXrRequest(const Args& a) { RT; if (rt->host->xr()) rt->host->xr()->request(); else rt->xrEvent("failed", "no headset"); }
static void nXrRefSpace(const Args& a) { RT; a.GetReturnValue().Set(rt->host->xr() && rt->host->xr()->refSpace(str(iso, a[0]))); }
static void nXrRates(const Args& a) {
  RT;
  auto r = rt->host->xr() ? rt->host->xr()->rates() : std::vector<float>();
  auto arr = v8::Array::New(iso, (int)r.size());
  for (size_t i = 0; i < r.size(); i++) arr->Set(iso->GetCurrentContext(), (uint32_t)i, v8::Number::New(iso, r[i])).Check();
  a.GetReturnValue().Set(arr);
}
static void nXrRate(const Args& a) { RT; a.GetReturnValue().Set(rt->host->xr() ? rt->host->xr()->rate() : 0.0); }
static void nXrSetRate(const Args& a) { RT; a.GetReturnValue().Set(rt->host->xr() && rt->host->xr()->setRate((float)num(a, 0))); }
static void nXrLayer(const Args& a) {
  RT;
  int w = 0, h = 0;
  if (rt->host->xr()) rt->host->xr()->layer((float)num(a, 0), inum(a, 1) != 0, &w, &h);
  auto arr = v8::Array::New(iso, 2);
  arr->Set(iso->GetCurrentContext(), 0, v8::Integer::New(iso, w)).Check();
  arr->Set(iso->GetCurrentContext(), 1, v8::Integer::New(iso, h)).Check();
  a.GetReturnValue().Set(arr);
}
static void nXrFoveation(const Args& a) { RT; if (rt->host->xr()) rt->host->xr()->foveation((float)num(a, 0)); }
static void nXrNativeScale(const Args& a) { RT; a.GetReturnValue().Set(rt->host->xr() ? rt->host->xr()->nativeScale() : 1.0); }
static void nXrHaptic(const Args& a) { RT; if (rt->host->xr()) rt->host->xr()->haptic(inum(a, 0), (float)num(a, 1), (float)num(a, 2)); }
static void nXrEnd(const Args& a) { RT; if (rt->host->xr()) rt->host->xr()->end(); }
static void nXrDepth(const Args& a) { RT; if (rt->host->xr()) rt->host->xr()->depth((float)num(a, 0), (float)num(a, 1)); }

// ---------------------------------------------------------------- the runtime
Runtime::Runtime(Host* h, v8::Isolate* iso) : host(h), isolate(iso) {
  isolate->SetData(0, this);
  isolate->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
  canvas = std::make_unique<CanvasStore>(this);
  loadStorage();
}
Runtime::~Runtime() {
  workers.clear();
  audio.reset();
  fns_.clear();
  shellObj_.Reset();
  context.Reset();
}

void Runtime::report(const char* where, v8::TryCatch& tc) {
  errors_++;
  v8::HandleScope hs(isolate);
  auto ctx = isolate->GetCurrentContext();
  std::string msg = str(isolate, tc.Exception());
  auto m = tc.Message();
  if (!m.IsEmpty()) {
    msg += " (" + str(isolate, m->GetScriptResourceName()) + ":" + std::to_string(m->GetLineNumber(ctx).FromMaybe(0)) + ")";
  }
  v8::Local<v8::Value> st;
  if (tc.StackTrace(ctx).ToLocal(&st) && st->IsString()) msg += "\n" + str(isolate, st);
  host->log(3, std::string(where) + ": " + msg);
}

bool Runtime::run(const std::string& src, const char* name) {
  v8::HandleScope hs(isolate);
  auto ctx = context.Get(isolate);
  v8::Context::Scope cs(ctx);
  v8::TryCatch tc(isolate);
  v8::ScriptOrigin origin(isolate, v8str(isolate, name));
  v8::Local<v8::Script> script;
  if (!v8::Script::Compile(ctx, v8str(isolate, src), &origin).ToLocal(&script)) { report(name, tc); return false; }
  v8::Local<v8::Value> r;
  bool ok = script->Run(ctx).ToLocal(&r);
  if (!ok) report(name, tc);
  isolate->PerformMicrotaskCheckpoint();
  return ok;
}

bool Runtime::start(const std::string& prelude, const std::string& wprelude, const std::string& game, const std::vector<std::string>& extras) {
  workerPrelude = wprelude;
  {
    v8::HandleScope hs(isolate);
    auto ctx = v8::Context::New(isolate);
    context.Reset(isolate, ctx);
    v8::Context::Scope cs(ctx);
    auto n = v8::Object::New(isolate);
    setFn(isolate, n, "log", nLog);
    setFn(isolate, n, "now", nNow);
    setFn(isolate, n, "atob", nAtob);
    setFn(isolate, n, "btoa", nBtoa);
    setFn(isolate, n, "storageGet", nStorageGet);
    setFn(isolate, n, "storageSet", nStorageSet);
    setFn(isolate, n, "storageRemove", nStorageRemove);
    setFn(isolate, n, "storageKeys", nStorageKeys);
    setFn(isolate, n, "workerNew", nWorkerNew);
    setFn(isolate, n, "workerPost", nWorkerPost);
    setFn(isolate, n, "workerTerminate", nWorkerTerminate);
    setFn(isolate, n, "xrFrameBuf", nXrFrameBuf);
    setFn(isolate, n, "xrSupported", nXrSupported);
    setFn(isolate, n, "xrRequest", nXrRequest);
    setFn(isolate, n, "xrRefSpace", nXrRefSpace);
    setFn(isolate, n, "xrRates", nXrRates);
    setFn(isolate, n, "xrRate", nXrRate);
    setFn(isolate, n, "xrSetRate", nXrSetRate);
    setFn(isolate, n, "xrLayer", nXrLayer);
    setFn(isolate, n, "xrFoveation", nXrFoveation);
    setFn(isolate, n, "xrNativeScale", nXrNativeScale);
    setFn(isolate, n, "xrHaptic", nXrHaptic);
    setFn(isolate, n, "xrEnd", nXrEnd);
    setFn(isolate, n, "xrDepth", nXrDepth);
    n->Set(ctx, v8str(isolate, "userAgent"), v8str(isolate, host->userAgent())).Check();
    installGL(isolate, n);
    installCanvas(isolate, n);
    installAudio(isolate, n);
    ctx->Global()->Set(ctx, v8str(isolate, "__n"), n).Check();
  }
  if (!run(prelude, "prelude.js")) return false;
  {
    v8::HandleScope hs(isolate);
    auto ctx = context.Get(isolate);
    v8::Context::Scope cs(ctx);
    auto sh = ctx->Global()->Get(ctx, v8str(isolate, "__shell")).ToLocalChecked();
    if (!sh->IsObject()) { host->log(3, "prelude: no __shell"); return false; }
    shellObj_.Reset(isolate, sh.As<v8::Object>());
  }
  for (size_t i = 0; i < extras.size(); i++) if (!run(extras[i], ("init-" + std::to_string(i) + ".js").c_str())) return false;
  ok_ = run(game, "squash-vr.js");
  return ok_;
}

v8::Local<v8::Function> Runtime::fn(const char* name) {
  auto it = fns_.find(name);
  if (it != fns_.end()) return it->second.Get(isolate);
  auto ctx = context.Get(isolate);
  auto v = shellObj_.Get(isolate)->Get(ctx, v8str(isolate, name)).ToLocalChecked();
  auto f = v.As<v8::Function>();
  fns_[name].Reset(isolate, f);
  return f;
}

bool Runtime::call(const char* name, int argc, v8::Local<v8::Value>* argv, v8::Local<v8::Value>* result) {
  auto ctx = context.Get(isolate);
  v8::TryCatch tc(isolate);
  v8::Local<v8::Value> r;
  bool ok = fn(name)->Call(ctx, shellObj_.Get(isolate), argc, argv).ToLocal(&r);
  if (!ok) report(name, tc);
  else if (result) *result = r;
  isolate->PerformMicrotaskCheckpoint();
  return ok;
}

void Runtime::post(std::function<void()> f) {
  std::lock_guard<std::mutex> l(qm_);
  queue_.push_back(std::move(f));
}

void Runtime::tick() {
  host->pump(isolate);
  std::vector<std::function<void()>> q;
  { std::lock_guard<std::mutex> l(qm_); q.swap(queue_); }
  v8::HandleScope hs(isolate);
  auto ctx = context.Get(isolate);
  v8::Context::Scope cs(ctx);
  for (auto& f : q) f();
  if (audio) audio->deliver(this);
  v8::Local<v8::Value> argv[1] = { v8::Number::New(isolate, nowMs()) };
  call("tick", 1, argv);
}

void Runtime::raf(double t) {
  v8::HandleScope hs(isolate);
  v8::Context::Scope cs(context.Get(isolate));
  v8::Local<v8::Value> argv[1] = { v8::Number::New(isolate, t) };
  call("raf", 1, argv);
}

int Runtime::xrFrame(double tMs) {
  v8::HandleScope hs(isolate);
  v8::Context::Scope cs(context.Get(isolate));
  v8::Local<v8::Value> argv[1] = { v8::Number::New(isolate, tMs) };
  v8::Local<v8::Value> r;
  if (!call("xrFrame", 1, argv, &r)) return 0;
  return r->IsNumber() ? (int)r.As<v8::Number>()->Value() : 0;
}

bool Runtime::hasXrCallbacks() {
  v8::HandleScope hs(isolate);
  v8::Context::Scope cs(context.Get(isolate));
  v8::Local<v8::Value> r;
  return call("hasXrCallbacks", 0, nullptr, &r) && r->IsTrue();
}

void Runtime::xrEvent(const char* type, const std::string& arg) {
  v8::HandleScope hs(isolate);
  v8::Context::Scope cs(context.Get(isolate));
  v8::Local<v8::Value> argv[2] = { v8str(isolate, type), v8str(isolate, arg) };
  call("xrEvent", 2, argv);
}

bool Runtime::autoEnter() {
  v8::HandleScope hs(isolate);
  v8::Context::Scope cs(context.Get(isolate));
  v8::Local<v8::Value> r;
  return call("autoEnter", 0, nullptr, &r) && r->IsTrue();
}

std::string Runtime::status() {
  v8::HandleScope hs(isolate);
  v8::Context::Scope cs(context.Get(isolate));
  v8::Local<v8::Value> r;
  return call("status", 0, nullptr, &r) ? str(isolate, r) : std::string();
}

// ---- localStorage, kept as lengths and bytes: key, value, key, value...
void Runtime::loadStorage() {
  FILE* f = fopen(host->storageFile().c_str(), "rb");
  if (!f) return;
  auto rd = [&](std::string& s) {
    uint32_t n;
    if (fread(&n, 4, 1, f) != 1 || n > (64u << 20)) return false;
    s.resize(n);
    return n == 0 || fread(&s[0], 1, n, f) == n;
  };
  std::string k, v;
  while (rd(k) && rd(v)) storage[k] = v;
  fclose(f);
}
void Runtime::saveStorage() {
  std::string path = host->storageFile(), tmp = path + ".tmp";
  FILE* f = fopen(tmp.c_str(), "wb");
  if (!f) { host->log(2, "localStorage: cannot write " + tmp); return; }
  for (auto& kv : storage) {
    for (const std::string* s : { &kv.first, static_cast<const std::string*>(&kv.second) }) {
      uint32_t n = (uint32_t)s->size();
      fwrite(&n, 4, 1, f);
      fwrite(s->data(), 1, n, f);
    }
  }
  fclose(f);
  rename(tmp.c_str(), path.c_str());
}

// ---------------------------------------------------------------- workers
Worker::Worker(Runtime* main, int id_, std::string src) : id(id_), main_(main), src_(std::move(src)) {
  th_ = std::thread([this] { run(); });
}
Worker::~Worker() { terminate(); }
void Worker::terminate() {
  { std::lock_guard<std::mutex> l(m_); quit_ = true; }
  cv_.notify_all();
  if (th_.joinable()) th_.join();
}
void Worker::post(std::vector<uint8_t> msg) {
  { std::lock_guard<std::mutex> l(m_); inbox_.push_back(std::move(msg)); }
  cv_.notify_all();
}

struct WorkerCtx { Runtime* main; Worker* w; };
static void wLog(const Args& a) {
  auto* wc = static_cast<WorkerCtx*>(a.GetIsolate()->GetData(0));
  wc->main->host->log(inum(a, 0), "[worker] " + str(a.GetIsolate(), a[1]));
}
static void wPostToMain(const Args& a) {
  auto* wc = static_cast<WorkerCtx*>(a.GetIsolate()->GetData(0));
  bool ok = false;
  auto msg = serialize(a.GetIsolate(), a[0], &ok);
  if (!ok) { a.GetIsolate()->ThrowException(v8::Exception::Error(v8str(a.GetIsolate(), "postMessage: this value cannot be cloned"))); return; }
  Runtime* rt = wc->main;
  int id = wc->w->id;
  auto shared = std::make_shared<std::vector<uint8_t>>(std::move(msg));
  rt->post([rt, id, shared] {
    v8::Isolate* iso = rt->isolate;
    v8::Local<v8::Value> v;
    v8::TryCatch tc(iso);
    if (!deserialize(iso, *shared).ToLocal(&v)) { rt->report("worker message", tc); return; }
    auto ctx = iso->GetCurrentContext();
    auto sh = ctx->Global()->Get(ctx, v8str(iso, "__shell")).ToLocalChecked().As<v8::Object>();
    auto f = sh->Get(ctx, v8str(iso, "workerMessage")).ToLocalChecked().As<v8::Function>();
    v8::Local<v8::Value> argv[2] = { v8::Integer::New(iso, id), v };
    v8::Local<v8::Value> r;
    if (!f->Call(ctx, sh, 2, argv).ToLocal(&r)) rt->report("worker message", tc);
    iso->PerformMicrotaskCheckpoint();
  });
}

void Worker::run() {
  Host* host = main_->host;
  v8::Isolate* iso = host->newIsolate();
  if (!iso) { host->log(3, "worker: no isolate"); return; }
  WorkerCtx wc{ main_, this };
  {
    v8::Locker lk(iso);
    v8::Isolate::Scope is(iso);
    iso->SetData(0, &wc);
    iso->SetMicrotasksPolicy(v8::MicrotasksPolicy::kExplicit);
    v8::HandleScope hs(iso);
    auto ctx = v8::Context::New(iso);
    v8::Context::Scope cs(ctx);
    auto n = v8::Object::New(iso);
    setFn(iso, n, "log", wLog);
    setFn(iso, n, "now", nNow);
    setFn(iso, n, "postToMain", wPostToMain);
    ctx->Global()->Set(ctx, v8str(iso, "__n"), n).Check();
    auto runSrc = [&](const std::string& src, const char* name) {
      v8::TryCatch tc(iso);
      v8::ScriptOrigin origin(iso, v8str(iso, name));
      v8::Local<v8::Script> s;
      v8::Local<v8::Value> r;
      if (!v8::Script::Compile(ctx, v8str(iso, src), &origin).ToLocal(&s) || !s->Run(ctx).ToLocal(&r)) {
        host->log(3, std::string("worker ") + name + ": " + str(iso, tc.Exception()) +
                         (tc.Message().IsEmpty() ? "" : " line " + std::to_string(tc.Message()->GetLineNumber(ctx).FromMaybe(0))));
        return false;
      }
      iso->PerformMicrotaskCheckpoint();
      return true;
    };
    bool ok = runSrc(main_->workerPrelude, "worker_prelude.js") && runSrc(src_, "worker.js");
    if (!ok) {
      Runtime* rt = main_;
      int wid = id;
      rt->post([rt, wid] {
        v8::Isolate* i2 = rt->isolate;
        auto c2 = i2->GetCurrentContext();
        auto sh = c2->Global()->Get(c2, v8str(i2, "__shell")).ToLocalChecked().As<v8::Object>();
        auto f = sh->Get(c2, v8str(i2, "workerError")).ToLocalChecked().As<v8::Function>();
        v8::Local<v8::Value> argv[2] = { v8::Integer::New(i2, wid), v8str(i2, "the worker failed to start") };
        v8::TryCatch tc(i2);
        v8::Local<v8::Value> r;
        (void)f->Call(c2, sh, 2, argv).ToLocal(&r);
      });
    }
    auto sh = ctx->Global()->Get(ctx, v8str(iso, "__shell")).ToLocalChecked().As<v8::Object>();
    auto onMsg = sh->Get(ctx, v8str(iso, "message")).ToLocalChecked().As<v8::Function>();
    auto onTick = sh->Get(ctx, v8str(iso, "tick")).ToLocalChecked().As<v8::Function>();
    while (ok) {
      std::vector<uint8_t> msg;
      bool have = false;
      {
        std::unique_lock<std::mutex> l(m_);
        cv_.wait_for(l, std::chrono::milliseconds(20), [this] { return quit_ || !inbox_.empty(); });
        if (quit_) break;
        if (!inbox_.empty()) { msg = std::move(inbox_.front()); inbox_.pop_front(); have = true; }
      }
      v8::HandleScope h2(iso);
      if (have) {
        v8::TryCatch tc(iso);
        v8::Local<v8::Value> v, r;
        if (deserialize(iso, msg).ToLocal(&v)) {
          v8::Local<v8::Value> argv[1] = { v };
          if (!onMsg->Call(ctx, sh, 1, argv).ToLocal(&r)) host->log(3, "worker: " + str(iso, tc.Exception()));
        } else host->log(3, "worker: a message could not be read");
        iso->PerformMicrotaskCheckpoint();
      }
      v8::Local<v8::Value> argv[1] = { v8::Number::New(iso, nowMs()) };
      v8::Local<v8::Value> r;
      { v8::TryCatch tc(iso); (void)onTick->Call(ctx, sh, 1, argv).ToLocal(&r); }
      iso->PerformMicrotaskCheckpoint();
      host->pump(iso);
    }
  }
  host->disposeIsolate(iso);
}

}  // namespace shell
