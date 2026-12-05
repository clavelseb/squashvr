// Squash VR native shell: the core shared by the Android app and the Linux test build.
// The game's JavaScript runs in V8 with the browser it expects (js/prelude.js) rebuilt on the native functions here:
// WebGL 2 on OpenGL ES 3 (gl_bind.cpp), the 2D canvas on PlutoVG (canvas.cpp), Web Audio on the shell's own mixer
// (audio.cpp), WebXR on the platform's XR (the Host below: OpenXR on the headset, a simulated headset in the tests).
#pragma once
#include <v8.h>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace shell {

// ---- the frame data the platform fills for each XR frame (js/prelude.js reads the same layout)
// [0] display time (ms) | [1] head valid, [2..8] head pose (position 3, orientation 4)
// [9..31] left view: pose 7, projection 16 | [32..54] right view
// [55..96] left hand, [97..138] right hand: connected, grip valid, grip pose 7, aim valid, aim pose 7,
//          7 buttons x (pressed, touched, value), 4 axes (xr-standard: 0, 0, thumbstick x, thumbstick y)
// [139] stage valid, [140..146] stage pose, [147] number of bound points (<= 4), [148..155] points (x, z)
enum { F_TIME = 0, F_HEAD = 1, F_VIEW0 = 9, F_VIEW1 = 32, F_HAND0 = 55, F_HAND1 = 97, F_STAGE = 139, F_SIZE = 160,
       H_GRIP = 1, H_AIM = 9, H_BTN = 17, H_AXES = 38, HAND_SIZE = 42 };

// the platform's headset, as the page's WebXR needs it
class XrHost {
 public:
  virtual ~XrHost() {}
  virtual bool supported() = 0;
  virtual void request() = 0;                        // start a session; answer with Runtime::xrEvent("started" | "failed")
  virtual bool refSpace(const std::string& kind) = 0;  // 'local-floor' | 'local' | 'bounded-floor' | 'viewer'
  virtual std::vector<float> rates() = 0;            // refresh rates offered
  virtual float rate() = 0;                          // the one in use
  virtual bool setRate(float hz) = 0;
  virtual void layer(float scale, bool antialias, int* w, int* h) = 0;   // the eyes' framebuffer (both side by side)
  virtual void foveation(float level) = 0;           // 0..1
  virtual float nativeScale() = 0;
  virtual void haptic(int hand, float amplitude, float ms) = 0;
  virtual void end() = 0;
  virtual unsigned layerFbo() = 0;                   // the framebuffer the page draws the eyes into this frame
  virtual void depth(float nearZ, float farZ) {}     // the page's depthNear and depthFar (for the eyes' projections)
};

class AudioEngine;
class CanvasStore;
class Runtime;

// what the platform gives the shell
class Host {
 public:
  virtual ~Host() {}
  virtual void log(int level, const std::string& text) = 0;    // 0 debug, 1 info, 2 warning, 3 error
  virtual std::string storageFile() = 0;                         // where localStorage is kept
  virtual std::string userAgent() = 0;
  virtual bool readAsset(const std::string& name, std::vector<uint8_t>& out) = 0;
  virtual XrHost* xr() = 0;
  virtual unsigned defaultFbo() { return 0; }                   // the page's own canvas (no headset session)
  // the sound output. engine null: only say which rate the output runs at (and whether there is one). Then: start
  // pulling stereo float frames from the engine (false: no output; the mixer is driven by hand, as in the tests)
  virtual bool startAudio(AudioEngine* engine, int* sampleRate) = 0;
  virtual void pauseAudio(bool pause) = 0;
  // isolates for workers (each on its own thread)
  virtual v8::Isolate* newIsolate() = 0;
  virtual void disposeIsolate(v8::Isolate* isolate) = 0;
  virtual void pump(v8::Isolate* isolate) = 0;                   // run V8's pending tasks for this isolate
};

double nowMs();   // monotonic, ms

// a worker: its own isolate on its own thread, messages as V8 serializes them (the structured clone)
class Worker {
 public:
  Worker(Runtime* main, int id, std::string src);
  ~Worker();
  void post(std::vector<uint8_t> msg);
  void terminate();
  int id;
 private:
  void run();
  Runtime* main_;
  std::string src_;
  std::thread th_;
  std::mutex m_;
  std::condition_variable cv_;
  std::deque<std::vector<uint8_t>> inbox_;
  bool quit_ = false;
};

class Runtime {
 public:
  Runtime(Host* host, v8::Isolate* isolate);
  ~Runtime();
  // the prelude, then the game; false if either failed to run
  bool start(const std::string& prelude, const std::string& workerPrelude, const std::string& game,
             const std::vector<std::string>& extras = {});   // extras: run after the prelude, before the game (tests)
  void tick();                         // timers, messages from workers and the mixer, V8's tasks
  void raf(double t);                  // the page's requestAnimationFrame (no headset session)
  int xrFrame(double tMs);             // the session's frame callbacks; returns how many ran
  bool hasXrCallbacks();
  void xrEvent(const char* type, const std::string& arg = "");
  bool autoEnter();
  std::string status();
  double* frame() { return frame_; }
  void post(std::function<void()> fn);  // run on this thread at the next tick (thread-safe)
  void report(const char* where, v8::TryCatch& tc);
  bool ok() const { return ok_; }
  int errors() const { return errors_; }

  Host* host;
  v8::Isolate* isolate;
  v8::Global<v8::Context> context;
  std::unique_ptr<AudioEngine> audio;
  std::unique_ptr<CanvasStore> canvas;
  std::string workerPrelude;
  std::map<int, std::unique_ptr<Worker>> workers;
  int nextWorker = 1;
  std::map<std::string, std::string> storage;
  void saveStorage();
  static Runtime* from(v8::Isolate* iso) { return static_cast<Runtime*>(iso->GetData(0)); }

 private:
  v8::Local<v8::Function> fn(const char* name);
  bool run(const std::string& src, const char* name);
  void loadStorage();
  bool call(const char* name, int argc, v8::Local<v8::Value>* argv, v8::Local<v8::Value>* result = nullptr);
  double frame_[F_SIZE] = {0};
  v8::Global<v8::Object> shellObj_;
  std::map<std::string, v8::Global<v8::Function>> fns_;
  std::mutex qm_;
  std::vector<std::function<void()>> queue_;
  bool ok_ = false;
  int errors_ = 0;
};

// ---- V8 helpers (bindings)
using Args = v8::FunctionCallbackInfo<v8::Value>;
inline double num(const Args& a, int i) {
  v8::Local<v8::Value> v = a[i];
  if (v->IsNumber()) return v.As<v8::Number>()->Value();
  if (v->IsBoolean()) return v->IsTrue() ? 1 : 0;
  if (v->IsUndefined() || v->IsNull()) return 0;
  return v->NumberValue(a.GetIsolate()->GetCurrentContext()).FromMaybe(0);
}
inline int inum(const Args& a, int i) { double d = num(a, i); return d != d ? 0 : (int)d; }
std::string str(v8::Isolate* iso, v8::Local<v8::Value> v);
v8::Local<v8::String> v8str(v8::Isolate* iso, const std::string& s);
struct Bytes { void* data = nullptr; size_t len = 0; };
Bytes bytes(v8::Local<v8::Value> v);          // the memory of a typed array / ArrayBuffer (or nothing)
void setFn(v8::Isolate* iso, v8::Local<v8::Object> obj, const char* name, v8::FunctionCallback cb);
v8::Local<v8::Float32Array> externalF32(v8::Isolate* iso, std::shared_ptr<std::vector<float>> data);
std::vector<uint8_t> serialize(v8::Isolate* iso, v8::Local<v8::Value> v, bool* ok);
v8::MaybeLocal<v8::Value> deserialize(v8::Isolate* iso, const std::vector<uint8_t>& b);

// the natives of each part (installed on the page's __n)
void installGL(v8::Isolate* iso, v8::Local<v8::Object> n);
void installCanvas(v8::Isolate* iso, v8::Local<v8::Object> n);
void installAudio(v8::Isolate* iso, v8::Local<v8::Object> n);

}  // namespace shell
