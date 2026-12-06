// Squash VR native shell: the headset app (Meta Quest, Android, OpenXR). The game's JavaScript runs in V8 on the
// shell's core (src/core), as in the Quest Browser but in an app of its own: OpenXR for the headset (any refresh rate
// the headset offers apps), OpenGL ES 3 for the drawing, AAudio for the sound.
//
// One thread does the work: Android's events, OpenXR's frame loop, the game's JavaScript and its drawing. The sound
// has its own (AAudio's callback, pulling from the mixer), and so has the game's worker.
#include <android_native_app_glue.h>
#include <android/log.h>
#include <android/asset_manager.h>
#include <aaudio/AAudio.h>
#include <sys/system_properties.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <jni.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <libplatform/libplatform.h>
#include <v8.h>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>
#include "shell.h"
#include "audio.h"
#include "canvas.h"

using namespace shell;

namespace {

const char* TAG = "SquashVR";

// ---------------------------------------------------------------- logging: logcat, and a file the user can fetch
// (Android/data/com.clavelseb.squashvr/files/shell-log.txt)
std::mutex gLogM;
FILE* gLogFile = nullptr;
void logLine(int level, const std::string& text) {
  static const int PRI[] = { ANDROID_LOG_DEBUG, ANDROID_LOG_INFO, ANDROID_LOG_WARN, ANDROID_LOG_ERROR };
  __android_log_write(PRI[level < 0 ? 0 : level > 3 ? 3 : level], TAG, text.c_str());
  std::lock_guard<std::mutex> g(gLogM);
  if (gLogFile && level >= 1) {
    static long lines = 0;
    if (++lines < 20000) { fprintf(gLogFile, "%9.3f %c %s\n", nowMs() / 1000.0, "DIWE"[level < 0 ? 0 : level > 3 ? 3 : level], text.c_str()); fflush(gLogFile); }
  }
}
void say(int level, const char* fmt, ...) {
  char buf[4096];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  logLine(level, buf);
}

// ---------------------------------------------------------------- V8
std::unique_ptr<v8::Platform> gPlatform;
std::vector<uint8_t> gSnapshot;
v8::StartupData gBlob;
v8::Isolate* newV8Isolate() {
  v8::Isolate::CreateParams p;
  p.array_buffer_allocator_shared = std::shared_ptr<v8::ArrayBuffer::Allocator>(v8::ArrayBuffer::Allocator::NewDefaultAllocator());
  return v8::Isolate::New(p);
}

// ---------------------------------------------------------------- sound (AAudio)
struct Sound {
  AAudioStream* stream = nullptr;
  std::atomic<AudioEngine*> engine{ nullptr };
  int rate = 48000;
  std::atomic<bool> paused{ false };
  std::mutex m;
  static aaudio_data_callback_result_t data(AAudioStream*, void* user, void* out, int32_t frames) {
    auto* s = static_cast<Sound*>(user);
    AudioEngine* e = s->engine.load();
    if (e && !s->paused) e->render(static_cast<float*>(out), frames);
    else memset(out, 0, sizeof(float) * 2 * frames);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
  }
  static void error(AAudioStream*, void* user, aaudio_result_t err) {
    auto* s = static_cast<Sound*>(user);
    say(2, "audio: stream error %s", AAudio_convertResultToText(err));
    if (err == AAUDIO_ERROR_DISCONNECTED) std::thread([s] { std::lock_guard<std::mutex> g(s->m); s->closeLocked(); s->openLocked(); if (!s->paused) s->startLocked(); }).detach();
  }
  bool openLocked() {
    AAudioStreamBuilder* b = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return false;
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setChannelCount(b, 2);
    AAudioStreamBuilder_setSampleRate(b, rate);
    AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setContentType(b, AAUDIO_CONTENT_TYPE_SONIFICATION);
    AAudioStreamBuilder_setDataCallback(b, data, this);
    AAudioStreamBuilder_setErrorCallback(b, error, this);
    aaudio_result_t r = AAudioStreamBuilder_openStream(b, &stream);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK) { say(3, "audio: cannot open the output: %s", AAudio_convertResultToText(r)); stream = nullptr; return false; }
    int got = AAudioStream_getSampleRate(stream);
    say(1, "audio: output open, %d Hz, %d frames a burst", got, AAudioStream_getFramesPerBurst(stream));
    if (got != rate) say(2, "audio: the output runs at %d Hz, not %d", got, rate);
    return true;
  }
  void startLocked() { if (stream) AAudioStream_requestStart(stream); }
  void closeLocked() { if (stream) { AAudioStream_requestStop(stream); AAudioStream_close(stream); stream = nullptr; } }
  void pause(bool p) {
    std::lock_guard<std::mutex> g(m);
    paused = p;
    if (!stream) return;
    if (p) AAudioStream_requestPause(stream); else AAudioStream_requestStart(stream);
  }
  void close() { std::lock_guard<std::mutex> g(m); closeLocked(); engine = nullptr; }
};

// ---------------------------------------------------------------- matrices
void projection(const XrFovf& f, float n, float fa, double* m) {
  float l = tanf(f.angleLeft), r = tanf(f.angleRight), u = tanf(f.angleUp), d = tanf(f.angleDown);
  float w = r - l, h = u - d;
  for (int i = 0; i < 16; i++) m[i] = 0;
  m[0] = 2 / w; m[5] = 2 / h; m[8] = (r + l) / w; m[9] = (u + d) / h;
  m[10] = -(fa + n) / (fa - n); m[11] = -1; m[14] = -2 * fa * n / (fa - n);
}
void putPose(double* F, const XrPosef& p) {
  F[0] = p.position.x; F[1] = p.position.y; F[2] = p.position.z;
  F[3] = p.orientation.x; F[4] = p.orientation.y; F[5] = p.orientation.z; F[6] = p.orientation.w;
}
bool poseValid(XrSpaceLocationFlags f) { return (f & XR_SPACE_LOCATION_POSITION_VALID_BIT) && (f & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT); }

#define XRCHK(call) xrCheck((call), #call)

// ---------------------------------------------------------------- the headset (OpenXR)
class Headset : public XrHost {
 public:
  android_app* app = nullptr;
  Runtime* rt = nullptr;
  XrInstance inst = XR_NULL_HANDLE;
  XrSystemId sys = XR_NULL_SYSTEM_ID;
  XrSession session = XR_NULL_HANDLE;
  XrSpace base = XR_NULL_HANDLE, viewSpace = XR_NULL_HANDLE, stage = XR_NULL_HANDLE;
  XrReferenceSpaceType baseType = XR_REFERENCE_SPACE_TYPE_LOCAL;
  XrSessionState state = XR_SESSION_STATE_UNKNOWN;
  bool running = false, exitRequested = false, quit = false;
  bool pageWants = false, pageActive = false;
  std::set<std::string> exts;
  XrViewConfigurationView vcv[2]{};
  // the eyes' swapchain: one image for both eyes, side by side
  XrSwapchain sc = XR_NULL_HANDLE;
  int scW = 0, scH = 0;
  int64_t scFormat = 0;
  std::vector<XrSwapchainImageOpenGLESKHR> images;
  std::vector<GLuint> fbos;
  GLuint depthRb = 0, curFbo = 0;
  int samples = 4;
  float nearZ = 0.1f, farZ = 1000.f;
  // refresh rates, foveation, performance
  std::vector<float> offered;
  float current = 0;
  float fovLevel = 0;
  bool fovDirty = false;
  PFN_xrEnumerateDisplayRefreshRatesFB xrEnumRates = nullptr;
  PFN_xrGetDisplayRefreshRateFB xrGetRate = nullptr;
  PFN_xrRequestDisplayRefreshRateFB xrRequestRate = nullptr;
  PFN_xrCreateFoveationProfileFB xrCreateFov = nullptr;
  PFN_xrDestroyFoveationProfileFB xrDestroyFov = nullptr;
  PFN_xrUpdateSwapchainFB xrUpdateSc = nullptr;
  PFN_xrPerfSettingsSetPerformanceLevelEXT xrPerf = nullptr;
  PFN_xrSetAndroidApplicationThreadKHR xrThread = nullptr;
  // the headset's own timings (XR_META_performance_metrics): the app's GPU and CPU time per frame, how busy they are
  PFN_xrEnumeratePerformanceMetricsCounterPathsMETA xrMetricPaths = nullptr;
  PFN_xrSetPerformanceMetricsStateMETA xrMetricState = nullptr;
  PFN_xrQueryPerformanceMetricsCounterMETA xrMetricQuery = nullptr;
  struct Metric { XrPath path; const char* label; double sum = 0, max = 0, last = 0; int n = 0, unit = 0; };
  std::vector<Metric> metrics;
  double metricAt = 0;
  PFNGLFRAMEBUFFERTEXTURE2DMULTISAMPLEEXTPROC glFbTexMs = nullptr;
  PFNGLRENDERBUFFERSTORAGEMULTISAMPLEEXTPROC glRbMs = nullptr;
  bool srgbWriteControl = false;
  // controllers
  XrActionSet set = XR_NULL_HANDLE;
  XrAction aGrip = XR_NULL_HANDLE, aAim = XR_NULL_HANDLE, aTrigger = XR_NULL_HANDLE, aTriggerTouch = XR_NULL_HANDLE, aSqueeze = XR_NULL_HANDLE,
           aStick = XR_NULL_HANDLE, aStickClick = XR_NULL_HANDLE, aStickTouch = XR_NULL_HANDLE, aBtn1 = XR_NULL_HANDLE, aBtn1Touch = XR_NULL_HANDLE,
           aBtn2 = XR_NULL_HANDLE, aBtn2Touch = XR_NULL_HANDLE, aRest = XR_NULL_HANDLE, aHaptic = XR_NULL_HANDLE;
  XrPath hand[2] = { XR_NULL_PATH, XR_NULL_PATH };
  XrSpace grip[2] = { XR_NULL_HANDLE, XR_NULL_HANDLE }, aim[2] = { XR_NULL_HANDLE, XR_NULL_HANDLE };
  // the room
  bool stageOk = false, boundsOk = false;
  XrExtent2Df bounds{ 0, 0 };
  // time: the page's clock from the frames' display times
  XrTime t0 = 0;
  double tBase = 0;
  long frames = 0, pageFrames = 0;
  // for the log: frames the display waited for (a vsync missed), the game's time a frame (its JavaScript and GL calls)
  XrTime lastPdt = 0;
  long late = 0;
  double pageMsSum = 0, pageMsMax = 0;
  long pageMsN = 0;

  bool xrCheck(XrResult r, const char* what) {
    if (XR_SUCCEEDED(r)) return true;
    char s[XR_MAX_RESULT_STRING_SIZE] = "?";
    if (inst) xrResultToString(inst, r, s);
    say(3, "openxr: %s: %s (%d)", what, s, (int)r);
    return false;
  }
  template <class T> void fn(const char* name, T* out) {
    if (xrGetInstanceProcAddr(inst, name, reinterpret_cast<PFN_xrVoidFunction*>(out)) != XR_SUCCESS) *out = nullptr;
  }
  bool has(const char* e) const { return exts.count(e) > 0; }

  // the instance and the system: before the game starts (it asks at once whether VR is there)
  bool init(android_app* a) {
    app = a;
    PFN_xrInitializeLoaderKHR initLoader = nullptr;
    xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR", reinterpret_cast<PFN_xrVoidFunction*>(&initLoader));
    if (initLoader) {
      XrLoaderInitInfoAndroidKHR li{ XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR };
      li.applicationVM = app->activity->vm;
      li.applicationContext = app->activity->clazz;
      initLoader(reinterpret_cast<const XrLoaderInitInfoBaseHeaderKHR*>(&li));
    }
    uint32_t n = 0;
    xrEnumerateInstanceExtensionProperties(nullptr, 0, &n, nullptr);
    std::vector<XrExtensionProperties> props(n, { XR_TYPE_EXTENSION_PROPERTIES });
    xrEnumerateInstanceExtensionProperties(nullptr, n, &n, props.data());
    std::set<std::string> avail;
    std::string list;
    for (auto& p : props) { avail.insert(p.extensionName); list += std::string(p.extensionName) + " "; }
    say(1, "openxr: %u extensions: %s", n, list.c_str());
    const char* want[] = { XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME, XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME, "XR_FB_display_refresh_rate",
                           "XR_FB_foveation", "XR_FB_foveation_configuration", "XR_FB_swapchain_update_state", "XR_EXT_performance_settings",
                           "XR_KHR_android_thread_settings", "XR_EXT_local_floor", "XR_META_performance_metrics" };
    std::vector<const char*> on;
    for (const char* e : want) if (avail.count(e)) { on.push_back(e); exts.insert(e); }
    if (!has(XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME)) { say(3, "openxr: no OpenGL ES support"); return false; }
    XrInstanceCreateInfoAndroidKHR ai{ XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR };
    ai.applicationVM = app->activity->vm;
    ai.applicationActivity = app->activity->clazz;
    XrInstanceCreateInfo ci{ XR_TYPE_INSTANCE_CREATE_INFO };
    ci.next = &ai;
    strcpy(ci.applicationInfo.applicationName, "Squash VR");
    ci.applicationInfo.applicationVersion = 1;
    strcpy(ci.applicationInfo.engineName, "SquashVR shell");
    ci.applicationInfo.engineVersion = 1;
    ci.applicationInfo.apiVersion = XR_API_VERSION_1_1;
    ci.enabledExtensionCount = (uint32_t)on.size();
    ci.enabledExtensionNames = on.data();
    XrResult r = xrCreateInstance(&ci, &inst);
    if (r == XR_ERROR_API_VERSION_UNSUPPORTED) {
      say(2, "openxr: 1.1 not supported, asking for 1.0");
      ci.applicationInfo.apiVersion = XR_API_VERSION_1_0;
      r = xrCreateInstance(&ci, &inst);
    }
    if (!XRCHK(r)) return false;
    XrInstanceProperties ip{ XR_TYPE_INSTANCE_PROPERTIES };
    xrGetInstanceProperties(inst, &ip);
    say(1, "openxr: runtime %s %d.%d.%d, asked for API %d.%d", ip.runtimeName, (int)XR_VERSION_MAJOR(ip.runtimeVersion), (int)XR_VERSION_MINOR(ip.runtimeVersion),
         (int)XR_VERSION_PATCH(ip.runtimeVersion), (int)XR_VERSION_MAJOR(ci.applicationInfo.apiVersion), (int)XR_VERSION_MINOR(ci.applicationInfo.apiVersion));
    XrSystemGetInfo sg{ XR_TYPE_SYSTEM_GET_INFO };
    sg.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (!XRCHK(xrGetSystem(inst, &sg, &sys))) return false;
    XrSystemProperties sp{ XR_TYPE_SYSTEM_PROPERTIES };
    xrGetSystemProperties(inst, sys, &sp);
    say(1, "openxr: system %s, max swapchain %ux%u, %u layers", sp.systemName, sp.graphicsProperties.maxSwapchainImageWidth,
         sp.graphicsProperties.maxSwapchainImageHeight, sp.graphicsProperties.maxLayerCount);
    uint32_t nv = 0;
    xrEnumerateViewConfigurationViews(inst, sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &nv, nullptr);
    vcv[0] = vcv[1] = { XR_TYPE_VIEW_CONFIGURATION_VIEW };
    nv = 2;
    if (!XRCHK(xrEnumerateViewConfigurationViews(inst, sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &nv, vcv))) return false;
    say(1, "openxr: each eye %ux%u (at most %ux%u), %u samples", vcv[0].recommendedImageRectWidth, vcv[0].recommendedImageRectHeight,
         vcv[0].maxImageRectWidth, vcv[0].maxImageRectHeight, vcv[0].recommendedSwapchainSampleCount);
    if (has("XR_FB_display_refresh_rate")) { fn("xrEnumerateDisplayRefreshRatesFB", &xrEnumRates); fn("xrGetDisplayRefreshRateFB", &xrGetRate); fn("xrRequestDisplayRefreshRateFB", &xrRequestRate); }
    if (has("XR_FB_foveation")) { fn("xrCreateFoveationProfileFB", &xrCreateFov); fn("xrDestroyFoveationProfileFB", &xrDestroyFov); }
    if (has("XR_FB_swapchain_update_state")) fn("xrUpdateSwapchainFB", &xrUpdateSc);
    if (has("XR_EXT_performance_settings")) fn("xrPerfSettingsSetPerformanceLevelEXT", &xrPerf);
    if (has("XR_KHR_android_thread_settings")) fn("xrSetAndroidApplicationThreadKHR", &xrThread);
    if (has("XR_META_performance_metrics")) {
      fn("xrEnumeratePerformanceMetricsCounterPathsMETA", &xrMetricPaths); fn("xrSetPerformanceMetricsStateMETA", &xrMetricState);
      fn("xrQueryPerformanceMetricsCounterMETA", &xrMetricQuery);
    }
    return true;
  }

  // the session: once Android has resumed the app; GL must be current
  bool createSession(EGLDisplay dpy, EGLConfig cfg, EGLContext ctx) {
    PFN_xrGetOpenGLESGraphicsRequirementsKHR req = nullptr;
    fn("xrGetOpenGLESGraphicsRequirementsKHR", &req);
    XrGraphicsRequirementsOpenGLESKHR gr{ XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR };
    if (req) req(inst, sys, &gr);
    XrGraphicsBindingOpenGLESAndroidKHR gb{ XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR };
    gb.display = dpy; gb.config = cfg; gb.context = ctx;
    XrSessionCreateInfo sci{ XR_TYPE_SESSION_CREATE_INFO };
    sci.next = &gb;
    sci.systemId = sys;
    if (!XRCHK(xrCreateSession(inst, &sci, &session))) return false;
    // spaces: the floor under the player (local-floor), else the room's (stage), else the head's start (local)
    uint32_t n = 0;
    xrEnumerateReferenceSpaces(session, 0, &n, nullptr);
    std::vector<XrReferenceSpaceType> types(n);
    xrEnumerateReferenceSpaces(session, n, &n, types.data());
    bool hasLocalFloor = false, hasStage = false;
    for (auto t : types) { if (t == XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR) hasLocalFloor = true; if (t == XR_REFERENCE_SPACE_TYPE_STAGE) hasStage = true; }
    XrReferenceSpaceCreateInfo rs{ XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
    rs.poseInReferenceSpace.orientation.w = 1;
    baseType = hasLocalFloor ? XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR : hasStage ? XR_REFERENCE_SPACE_TYPE_STAGE : XR_REFERENCE_SPACE_TYPE_LOCAL;
    rs.referenceSpaceType = baseType;
    if (!XRCHK(xrCreateReferenceSpace(session, &rs, &base))) return false;
    say(1, "openxr: the game's floor is the %s space", hasLocalFloor ? "local-floor" : hasStage ? "stage" : "local (no floor: the game adds a standing height)");
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    XRCHK(xrCreateReferenceSpace(session, &rs, &viewSpace));
    if (hasStage) { rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE; stageOk = XRCHK(xrCreateReferenceSpace(session, &rs, &stage)); }
    readBounds();
    if (!makeActions()) say(3, "openxr: the controllers could not be set up");
    // GL extensions the eyes' framebuffers use
    const char* ge = (const char*)glGetString(GL_EXTENSIONS);
    std::string gs = ge ? ge : "";
    srgbWriteControl = gs.find("GL_EXT_sRGB_write_control") != std::string::npos;
    if (gs.find("GL_EXT_multisampled_render_to_texture") != std::string::npos) {
      glFbTexMs = (PFNGLFRAMEBUFFERTEXTURE2DMULTISAMPLEEXTPROC)eglGetProcAddress("glFramebufferTexture2DMultisampleEXT");
      glRbMs = (PFNGLRENDERBUFFERSTORAGEMULTISAMPLEEXTPROC)eglGetProcAddress("glRenderbufferStorageMultisampleEXT");
    }
    say(1, "gl: %s, %s; sRGB write control %s, multisampled render to texture %s", glGetString(GL_RENDERER), glGetString(GL_VERSION),
         srgbWriteControl ? "yes" : "no", glFbTexMs ? "yes" : "no");
    if (xrEnumRates) {
      uint32_t k = 0;
      xrEnumRates(session, 0, &k, nullptr);
      offered.resize(k);
      xrEnumRates(session, k, &k, offered.data());
      std::string s;
      for (float r : offered) s += std::to_string((int)lroundf(r)) + " ";
      say(1, "openxr: refresh rates offered: %s", s.c_str());
    }
    if (xrGetRate) xrGetRate(session, &current);
    return true;
  }

  void readBounds() {
    boundsOk = false;
    if (!stageOk) return;
    XrResult r = xrGetReferenceSpaceBoundsRect(session, XR_REFERENCE_SPACE_TYPE_STAGE, &bounds);
    boundsOk = r == XR_SUCCESS && bounds.width > 0.5f && bounds.height > 0.5f;
    if (boundsOk) say(1, "openxr: the room's play area: %.2f x %.2f m", bounds.width, bounds.height);
  }

  bool makeActions() {
    XrActionSetCreateInfo si{ XR_TYPE_ACTION_SET_CREATE_INFO };
    strcpy(si.actionSetName, "squash");
    strcpy(si.localizedActionSetName, "Squash");
    if (!XRCHK(xrCreateActionSet(inst, &si, &set))) return false;
    XRCHK(xrStringToPath(inst, "/user/hand/left", &hand[0]));
    XRCHK(xrStringToPath(inst, "/user/hand/right", &hand[1]));
    auto act = [&](XrAction* a, const char* name, XrActionType type) {
      XrActionCreateInfo ci{ XR_TYPE_ACTION_CREATE_INFO };
      ci.actionType = type;
      strcpy(ci.actionName, name);
      strcpy(ci.localizedActionName, name);
      ci.countSubactionPaths = 2;
      ci.subactionPaths = hand;
      return XRCHK(xrCreateAction(set, &ci, a));
    };
    bool ok = act(&aGrip, "grip", XR_ACTION_TYPE_POSE_INPUT) && act(&aAim, "aim", XR_ACTION_TYPE_POSE_INPUT) &&
              act(&aTrigger, "trigger", XR_ACTION_TYPE_FLOAT_INPUT) && act(&aTriggerTouch, "trigger_touch", XR_ACTION_TYPE_BOOLEAN_INPUT) &&
              act(&aSqueeze, "squeeze", XR_ACTION_TYPE_FLOAT_INPUT) && act(&aStick, "thumbstick", XR_ACTION_TYPE_VECTOR2F_INPUT) &&
              act(&aStickClick, "thumbstick_click", XR_ACTION_TYPE_BOOLEAN_INPUT) && act(&aStickTouch, "thumbstick_touch", XR_ACTION_TYPE_BOOLEAN_INPUT) &&
              act(&aBtn1, "button_lower", XR_ACTION_TYPE_BOOLEAN_INPUT) && act(&aBtn1Touch, "button_lower_touch", XR_ACTION_TYPE_BOOLEAN_INPUT) &&
              act(&aBtn2, "button_upper", XR_ACTION_TYPE_BOOLEAN_INPUT) && act(&aBtn2Touch, "button_upper_touch", XR_ACTION_TYPE_BOOLEAN_INPUT) &&
              act(&aRest, "thumbrest_touch", XR_ACTION_TYPE_BOOLEAN_INPUT) && act(&aHaptic, "haptic", XR_ACTION_TYPE_VIBRATION_OUTPUT);
    if (!ok) return false;
    std::vector<XrActionSuggestedBinding> b;
    auto bind = [&](XrAction a, const char* path) {
      XrPath p;
      if (XRCHK(xrStringToPath(inst, path, &p))) b.push_back({ a, p });
    };
    for (const char* h : { "left", "right" }) {
      std::string s = std::string("/user/hand/") + h;
      bool L = h[0] == 'l';
      bind(aGrip, (s + "/input/grip/pose").c_str());
      bind(aAim, (s + "/input/aim/pose").c_str());
      bind(aTrigger, (s + "/input/trigger/value").c_str());
      bind(aTriggerTouch, (s + "/input/trigger/touch").c_str());
      bind(aSqueeze, (s + "/input/squeeze/value").c_str());
      bind(aStick, (s + "/input/thumbstick").c_str());
      bind(aStickClick, (s + "/input/thumbstick/click").c_str());
      bind(aStickTouch, (s + "/input/thumbstick/touch").c_str());
      bind(aBtn1, (s + (L ? "/input/x/click" : "/input/a/click")).c_str());
      bind(aBtn1Touch, (s + (L ? "/input/x/touch" : "/input/a/touch")).c_str());
      bind(aBtn2, (s + (L ? "/input/y/click" : "/input/b/click")).c_str());
      bind(aBtn2Touch, (s + (L ? "/input/y/touch" : "/input/b/touch")).c_str());
      bind(aRest, (s + "/input/thumbrest/touch").c_str());
      bind(aHaptic, (s + "/output/haptic").c_str());
    }
    XrPath profile;
    XRCHK(xrStringToPath(inst, "/interaction_profiles/oculus/touch_controller", &profile));
    XrInteractionProfileSuggestedBinding sb{ XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING };
    sb.interactionProfile = profile;
    sb.countSuggestedBindings = (uint32_t)b.size();
    sb.suggestedBindings = b.data();
    if (!XRCHK(xrSuggestInteractionProfileBindings(inst, &sb))) return false;
    for (int i = 0; i < 2; i++) {
      XrActionSpaceCreateInfo ac{ XR_TYPE_ACTION_SPACE_CREATE_INFO };
      ac.subactionPath = hand[i];
      ac.poseInActionSpace.orientation.w = 1;
      ac.action = aGrip; XRCHK(xrCreateActionSpace(session, &ac, &grip[i]));
      ac.action = aAim; XRCHK(xrCreateActionSpace(session, &ac, &aim[i]));
    }
    XrSessionActionSetsAttachInfo at{ XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO };
    at.countActionSets = 1;
    at.actionSets = &set;
    return XRCHK(xrAttachSessionActionSets(session, &at));
  }

  // ---- XrHost: what the page asks for
  bool supported() override { return sys != XR_NULL_SYSTEM_ID; }
  void request() override {
    pageWants = true;
    say(1, "page: asks for the VR session");
    maybeStartPage();
  }
  void maybeStartPage() {
    if (pageWants && !pageActive && running) {
      pageActive = true;
      rt->post([this] { rt->xrEvent("started"); });
    }
  }
  bool refSpace(const std::string& k) override {
    if (k == "local-floor") return baseType != XR_REFERENCE_SPACE_TYPE_LOCAL;
    if (k == "local" || k == "viewer") return true;
    if (k == "bounded-floor") return stageOk && boundsOk;
    return false;
  }
  std::vector<float> rates() override { return offered; }
  float rate() override { if (xrGetRate && session) xrGetRate(session, &current); return current; }
  bool setRate(float hz) override {
    if (!xrRequestRate || !session) return false;
    float best = 0;
    for (float r : offered) if (fabsf(r - hz) < 0.6f) best = r;
    // not on the list: asked anyway (Quest 3 takes any whole rate from 72 to 207 Hz, listed or not), as the browser does
    bool listed = best != 0;
    if (!listed) best = roundf(hz);
    XrResult r = xrRequestRate(session, best);
    say(XR_SUCCEEDED(r) ? 1 : 2, "page: asks for %.0f Hz%s: %s", best, listed ? "" : " (not on the list)", XR_SUCCEEDED(r) ? "requested" : "refused");
    return XR_SUCCEEDED(r);
  }
  void layer(float scale, bool aa, int* w, int* h) override {
    scale = std::max(0.5f, std::min(scale, 1.5f));
    int ew = std::min((int)lroundf(vcv[0].recommendedImageRectWidth * scale), (int)vcv[0].maxImageRectWidth);
    int eh = std::min((int)lroundf(vcv[0].recommendedImageRectHeight * scale), (int)vcv[0].maxImageRectHeight);
    samples = aa ? 4 : 1;
    makeSwapchain(ew * 2, eh);
    *w = scW; *h = scH;
  }
  void foveation(float level) override { fovLevel = level; fovDirty = true; }
  float nativeScale() override { return 1; }
  void haptic(int h, float amp, float ms) override {
    if (!session || !aHaptic || h < 0 || h > 1) return;
    XrHapticVibration v{ XR_TYPE_HAPTIC_VIBRATION };
    v.amplitude = amp;
    v.duration = (XrDuration)(ms * 1e6);
    v.frequency = XR_FREQUENCY_UNSPECIFIED;
    XrHapticActionInfo hi{ XR_TYPE_HAPTIC_ACTION_INFO };
    hi.action = aHaptic;
    hi.subactionPath = hand[h];
    xrApplyHapticFeedback(session, &hi, reinterpret_cast<XrHapticBaseHeader*>(&v));
  }
  void end() override {
    // the page's Exit VR: the app is VR only, so it closes (back to the headset's home)
    say(1, "page: ends the session; the app closes");
    if (session && running) { xrRequestExitSession(session); exitRequested = true; }
    else quit = true;
  }
  unsigned layerFbo() override { return curFbo; }
  void depth(float n, float f) override { if (n > 0 && f > n) { nearZ = n; farZ = f; } }

  void startMetrics() {
    metrics.clear();
    if (!xrMetricPaths || !xrMetricState || !xrMetricQuery) return;
    XrPerformanceMetricsStateMETA st{ XR_TYPE_PERFORMANCE_METRICS_STATE_META };
    st.enabled = XR_TRUE;
    if (!XRCHK(xrMetricState(session, &st))) return;
    uint32_t n = 0;
    if (XR_FAILED(xrMetricPaths(inst, 0, &n, nullptr)) || !n) return;
    std::vector<XrPath> paths(n);
    xrMetricPaths(inst, n, &n, paths.data());
    static const struct { const char* end; const char* label; } keep[] = {
      { "/app/gpu_frametime", "app GPU" }, { "/app/cpu_frametime", "app CPU" }, { "/compositor/gpu_frametime", "compositor GPU" },
      { "/device/gpu_utilization", "GPU busy" },
      { "/device/cpu_utilization_average", "CPU busy (average core)" }, { "/device/cpu_utilization_worst", "CPU busy (busiest core)" },
      { "/compositor/dropped_frame_count", "compositor dropped" } };
    std::string all;
    for (XrPath p : paths) {
      char buf[XR_MAX_PATH_LENGTH];
      uint32_t len = 0;
      if (XR_FAILED(xrPathToString(inst, p, sizeof buf, &len, buf))) continue;
      all += std::string(buf) + " ";
      size_t bl = strlen(buf);
      for (auto& k : keep) {
        size_t kl = strlen(k.end);
        if (bl >= kl && !strcmp(buf + bl - kl, k.end)) { Metric m; m.path = p; m.label = k.label; metrics.push_back(m); }
      }
    }
    say(1, "openxr: performance counters: %s", all.c_str());
  }
  void sampleMetrics(double now) {
    if (metrics.empty() || now - metricAt < 250) return;
    metricAt = now;
    for (auto& m : metrics) {
      XrPerformanceMetricsCounterMETA c{ XR_TYPE_PERFORMANCE_METRICS_COUNTER_META };
      if (XR_FAILED(xrMetricQuery(session, m.path, &c)) || !(c.counterFlags & XR_PERFORMANCE_METRICS_COUNTER_ANY_VALUE_VALID_BIT_META)) continue;
      double v = (c.counterFlags & XR_PERFORMANCE_METRICS_COUNTER_FLOAT_VALUE_VALID_BIT_META) ? c.floatValue : (double)c.uintValue;
      m.unit = (int)c.counterUnit; m.last = v; m.sum += v; m.n++;
      if (v > m.max) m.max = v;
    }
  }
  // the counters since the last call (milliseconds and percentages: average and most; counts: the latest)
  std::string metricsText() {
    std::string out;
    char b[160];
    for (auto& m : metrics) {
      if (!m.n) continue;
      if (m.unit == XR_PERFORMANCE_METRICS_COUNTER_UNIT_MILLISECONDS_META) snprintf(b, sizeof b, "; %s %.2f ms (at most %.2f)", m.label, m.sum / m.n, m.max);
      else if (m.unit == XR_PERFORMANCE_METRICS_COUNTER_UNIT_PERCENTAGE_META) snprintf(b, sizeof b, "; %s %.0f %% (at most %.0f)", m.label, m.sum / m.n, m.max);
      else snprintf(b, sizeof b, "; %s %.0f", m.label, m.last);
      out += b;
      m.sum = 0; m.max = 0; m.n = 0;
    }
    return out;
  }

  void makeSwapchain(int w, int h) {
    if (sc && w == scW && h == scH) return;
    destroySwapchain();
    uint32_t n = 0;
    xrEnumerateSwapchainFormats(session, 0, &n, nullptr);
    std::vector<int64_t> fmts(n);
    xrEnumerateSwapchainFormats(session, n, &n, fmts.data());
    // sRGB storage: the game's shaders write sRGB values already, so the GL's conversion is turned off when drawing
    // (GL_EXT_sRGB_write_control) and the compositor reads the bytes as they are
    scFormat = 0;
    for (int64_t f : fmts) if (f == GL_SRGB8_ALPHA8 && srgbWriteControl) scFormat = f;
    if (!scFormat) for (int64_t f : fmts) if (f == GL_RGBA8) scFormat = f;
    if (!scFormat && n) scFormat = fmts[0];
    XrSwapchainCreateInfo ci{ XR_TYPE_SWAPCHAIN_CREATE_INFO };
    ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
    ci.format = scFormat;
    ci.sampleCount = 1;
    ci.width = w; ci.height = h;
    ci.faceCount = 1; ci.arraySize = 1; ci.mipCount = 1;
    if (!XRCHK(xrCreateSwapchain(session, &ci, &sc))) { sc = XR_NULL_HANDLE; return; }
    scW = w; scH = h;
    uint32_t k = 0;
    xrEnumerateSwapchainImages(sc, 0, &k, nullptr);
    images.assign(k, { XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR });
    xrEnumerateSwapchainImages(sc, k, &k, reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data()));
    bool ms = samples > 1 && glFbTexMs && glRbMs;
    glGenRenderbuffers(1, &depthRb);
    glBindRenderbuffer(GL_RENDERBUFFER, depthRb);
    if (ms) glRbMs(GL_RENDERBUFFER, samples, GL_DEPTH24_STENCIL8, w, h);
    else glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);
    fbos.assign(k, 0);
    glGenFramebuffers((GLsizei)k, fbos.data());
    for (uint32_t i = 0; i < k; i++) {
      glBindFramebuffer(GL_FRAMEBUFFER, fbos[i]);
      if (ms) glFbTexMs(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, images[i].image, 0, samples);
      else glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, images[i].image, 0);
      glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depthRb);
      GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
      if (st != GL_FRAMEBUFFER_COMPLETE) say(3, "gl: the eyes' framebuffer %u is not complete (0x%x)", i, st);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    say(1, "openxr: eyes' swapchain %dx%d, format 0x%llx, %u images, %s", w, h, (long long)scFormat, k, ms ? "4x MSAA" : "no MSAA");
    fovDirty = true;
  }
  void destroySwapchain() {
    if (!fbos.empty()) glDeleteFramebuffers((GLsizei)fbos.size(), fbos.data());
    fbos.clear();
    if (depthRb) glDeleteRenderbuffers(1, &depthRb);
    depthRb = 0;
    if (sc) xrDestroySwapchain(sc);
    sc = XR_NULL_HANDLE;
    images.clear();
    scW = scH = 0;
  }
  void applyFoveation() {
    fovDirty = false;
    if (!sc || !xrCreateFov || !xrUpdateSc) return;
    XrFoveationLevelProfileCreateInfoFB lp{ XR_TYPE_FOVEATION_LEVEL_PROFILE_CREATE_INFO_FB };
    // the game asks 0.4 (0.6 for a sharp image), and 0.25 more above 125 Hz: medium, then high, so that the extra it
    // asks for at the high rates is given (up to the first headset test both were medium)
    lp.level = fovLevel <= 0.01f ? XR_FOVEATION_LEVEL_NONE_FB : fovLevel < 0.2f ? XR_FOVEATION_LEVEL_LOW_FB : fovLevel < 0.62f ? XR_FOVEATION_LEVEL_MEDIUM_FB : XR_FOVEATION_LEVEL_HIGH_FB;
    lp.verticalOffset = 0;
    lp.dynamic = XR_FOVEATION_DYNAMIC_DISABLED_FB;
    XrFoveationProfileCreateInfoFB pc{ XR_TYPE_FOVEATION_PROFILE_CREATE_INFO_FB };
    pc.next = &lp;
    XrFoveationProfileFB prof = XR_NULL_HANDLE;
    if (!XRCHK(xrCreateFov(session, &pc, &prof))) return;
    XrSwapchainStateFoveationFB fs{ XR_TYPE_SWAPCHAIN_STATE_FOVEATION_FB };
    fs.profile = prof;
    XRCHK(xrUpdateSc(sc, reinterpret_cast<XrSwapchainStateBaseHeaderFB*>(&fs)));
    xrDestroyFov(prof);
    say(1, "openxr: foveation %.2f (level %d)", fovLevel, (int)lp.level);
  }

  // ---- OpenXR's events
  void pollEvents() {
    XrEventDataBuffer ev{ XR_TYPE_EVENT_DATA_BUFFER };
    while (xrPollEvent(inst, &ev) == XR_SUCCESS) {
      switch (ev.type) {
        case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED: {
          auto* e = reinterpret_cast<XrEventDataSessionStateChanged*>(&ev);
          state = e->state;
          say(1, "openxr: session state %d", (int)state);
          if (state == XR_SESSION_STATE_READY) {
            XrSessionBeginInfo bi{ XR_TYPE_SESSION_BEGIN_INFO };
            bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
            if (XRCHK(xrBeginSession(session, &bi))) {
              running = true;
              if (xrPerf) {
                xrPerf(session, XR_PERF_SETTINGS_DOMAIN_CPU_EXT, XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT);
                xrPerf(session, XR_PERF_SETTINGS_DOMAIN_GPU_EXT, XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT);
              }
              if (xrThread) {
                xrThread(session, XR_ANDROID_THREAD_TYPE_APPLICATION_MAIN_KHR, (uint32_t)gettid());
                xrThread(session, XR_ANDROID_THREAD_TYPE_RENDERER_MAIN_KHR, (uint32_t)gettid());
              }
              startMetrics();
              maybeStartPage();
            }
          } else if (state == XR_SESSION_STATE_STOPPING) {
            XRCHK(xrEndSession(session));
            running = false;
            if (exitRequested) quit = true;
          } else if (state == XR_SESSION_STATE_EXITING || state == XR_SESSION_STATE_LOSS_PENDING) {
            quit = true;
          }
          if (pageActive) {
            const char* vis = state == XR_SESSION_STATE_FOCUSED ? "visible" : state == XR_SESSION_STATE_VISIBLE ? "visible-blurred" : "hidden";
            std::string v = vis;
            rt->post([this, v] { rt->xrEvent("visibility", v); });
          }
          break;
        }
        case XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB: {
          auto* e = reinterpret_cast<XrEventDataDisplayRefreshRateChangedFB*>(&ev);
          current = e->toDisplayRefreshRate;
          say(1, "openxr: now %.0f Hz (was %.0f)", e->toDisplayRefreshRate, e->fromDisplayRefreshRate);
          if (pageActive) rt->post([this] { rt->xrEvent("framerate"); });
          break;
        }
        case XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING:
          readBounds();
          break;
        case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
          say(3, "openxr: instance loss pending");
          quit = true;
          break;
        default: break;
      }
      ev = { XR_TYPE_EVENT_DATA_BUFFER };
    }
  }

  // ---- one frame
  float fval(XrAction a, int h) { XrActionStateGetInfo gi{ XR_TYPE_ACTION_STATE_GET_INFO }; gi.action = a; gi.subactionPath = hand[h]; XrActionStateFloat s{ XR_TYPE_ACTION_STATE_FLOAT }; return XR_SUCCEEDED(xrGetActionStateFloat(session, &gi, &s)) && s.isActive ? s.currentState : 0; }
  bool bval(XrAction a, int h) { XrActionStateGetInfo gi{ XR_TYPE_ACTION_STATE_GET_INFO }; gi.action = a; gi.subactionPath = hand[h]; XrActionStateBoolean s{ XR_TYPE_ACTION_STATE_BOOLEAN }; return XR_SUCCEEDED(xrGetActionStateBoolean(session, &gi, &s)) && s.isActive && s.currentState; }
  XrVector2f vval(XrAction a, int h) { XrActionStateGetInfo gi{ XR_TYPE_ACTION_STATE_GET_INFO }; gi.action = a; gi.subactionPath = hand[h]; XrActionStateVector2f s{ XR_TYPE_ACTION_STATE_VECTOR2F }; if (XR_SUCCEEDED(xrGetActionStateVector2f(session, &gi, &s)) && s.isActive) return s.currentState; return { 0, 0 }; }
  bool active(XrAction a, int h) { XrActionStateGetInfo gi{ XR_TYPE_ACTION_STATE_GET_INFO }; gi.action = a; gi.subactionPath = hand[h]; XrActionStatePose s{ XR_TYPE_ACTION_STATE_POSE }; return XR_SUCCEEDED(xrGetActionStatePose(session, &gi, &s)) && s.isActive; }

  void frame() {
    XrFrameWaitInfo wi{ XR_TYPE_FRAME_WAIT_INFO };
    XrFrameState fs{ XR_TYPE_FRAME_STATE };
    if (!XRCHK(xrWaitFrame(session, &wi, &fs))) return;
    XrFrameBeginInfo bi{ XR_TYPE_FRAME_BEGIN_INFO };
    if (!XRCHK(xrBeginFrame(session, &bi))) return;
    frames++;
    if (lastPdt && fs.predictedDisplayPeriod > 0 && fs.predictedDisplayTime - lastPdt > fs.predictedDisplayPeriod * 3 / 2) late++;
    lastPdt = fs.predictedDisplayTime;
    if (!t0) { t0 = fs.predictedDisplayTime; tBase = nowMs(); }
    double tMs = tBase + (fs.predictedDisplayTime - t0) / 1e6;
    rt->tick();
    XrCompositionLayerProjection layer{ XR_TYPE_COMPOSITION_LAYER_PROJECTION };
    XrCompositionLayerProjectionView pv[2] = { { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW }, { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW } };
    const XrCompositionLayerBaseHeader* layers[1] = { reinterpret_cast<XrCompositionLayerBaseHeader*>(&layer) };
    uint32_t nLayers = 0;
    if (fs.shouldRender && pageActive && sc && rt->hasXrCallbacks()) {
      XrView views[2] = { { XR_TYPE_VIEW }, { XR_TYPE_VIEW } };
      XrViewState vs{ XR_TYPE_VIEW_STATE };
      XrViewLocateInfo li{ XR_TYPE_VIEW_LOCATE_INFO };
      li.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
      li.displayTime = fs.predictedDisplayTime;
      li.space = base;
      uint32_t nv = 0;
      if (XR_SUCCEEDED(xrLocateViews(session, &li, &vs, 2, &nv, views)) && nv == 2 && poseValid(vs.viewStateFlags)) {
        fill(fs.predictedDisplayTime, tMs, views);
        uint32_t idx = 0;
        XrSwapchainImageAcquireInfo ai{ XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
        XrSwapchainImageWaitInfo wi2{ XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
        wi2.timeout = XR_INFINITE_DURATION;
        if (XRCHK(xrAcquireSwapchainImage(sc, &ai, &idx)) && XRCHK(xrWaitSwapchainImage(sc, &wi2))) {
          if (fovDirty) applyFoveation();
          curFbo = fbos[idx];
          if (scFormat == GL_SRGB8_ALPHA8) glDisable(GL_FRAMEBUFFER_SRGB_EXT);
          double a0 = nowMs();
          int ran = rt->xrFrame(tMs);
          double ms = nowMs() - a0;
          pageMsSum += ms; pageMsN++; if (ms > pageMsMax) pageMsMax = ms;
          glBindFramebuffer(GL_FRAMEBUFFER, 0);
          XrSwapchainImageReleaseInfo ri{ XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
          XRCHK(xrReleaseSwapchainImage(sc, &ri));
          if (ran > 0) {
            pageFrames++;
            for (int i = 0; i < 2; i++) {
              pv[i].pose = views[i].pose;
              pv[i].fov = views[i].fov;
              pv[i].subImage.swapchain = sc;
              pv[i].subImage.imageRect.offset = { i * scW / 2, 0 };
              pv[i].subImage.imageRect.extent = { scW / 2, scH };
              pv[i].subImage.imageArrayIndex = 0;
            }
            layer.space = base;
            layer.viewCount = 2;
            layer.views = pv;
            nLayers = 1;
          }
        }
      }
    }
    XrFrameEndInfo ei{ XR_TYPE_FRAME_END_INFO };
    ei.displayTime = fs.predictedDisplayTime;
    ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    ei.layerCount = nLayers;
    ei.layers = nLayers ? layers : nullptr;
    XRCHK(xrEndFrame(session, &ei));
  }

  void fill(XrTime t, double tMs, const XrView* views) {
    double* F = rt->frame();
    memset(F, 0, sizeof(double) * F_SIZE);
    F[F_TIME] = tMs;
    XrSpaceLocation loc{ XR_TYPE_SPACE_LOCATION };
    if (XR_SUCCEEDED(xrLocateSpace(viewSpace, base, t, &loc)) && poseValid(loc.locationFlags)) { F[F_HEAD] = 1; putPose(F + F_HEAD + 1, loc.pose); }
    for (int i = 0; i < 2; i++) {
      double* V = F + (i ? F_VIEW1 : F_VIEW0);
      putPose(V, views[i].pose);
      projection(views[i].fov, nearZ, farZ, V + 7);
    }
    if (set) {
      XrActiveActionSet as{ set, XR_NULL_PATH };
      XrActionsSyncInfo si{ XR_TYPE_ACTIONS_SYNC_INFO };
      si.countActiveActionSets = 1;
      si.activeActionSets = &as;
      xrSyncActions(session, &si);
      for (int h = 0; h < 2; h++) {
        double* H = F + (h ? F_HAND1 : F_HAND0);
        if (!active(aGrip, h)) continue;
        H[0] = 1;
        XrSpaceLocation g{ XR_TYPE_SPACE_LOCATION }, a{ XR_TYPE_SPACE_LOCATION };
        if (XR_SUCCEEDED(xrLocateSpace(grip[h], base, t, &g)) && poseValid(g.locationFlags)) { H[H_GRIP] = 1; putPose(H + H_GRIP + 1, g.pose); }
        if (XR_SUCCEEDED(xrLocateSpace(aim[h], base, t, &a)) && poseValid(a.locationFlags)) { H[H_AIM] = 1; putPose(H + H_AIM + 1, a.pose); }
        // the xr-standard gamepad, as the Quest Browser gives it: trigger, squeeze, (no touchpad), thumbstick, A/X, B/Y, thumbrest
        float trig = fval(aTrigger, h), sq = fval(aSqueeze, h);
        double* B = H + H_BTN;
        auto btn = [&](int i, bool pressed, bool touched, double value) { B[3 * i] = pressed; B[3 * i + 1] = touched || pressed; B[3 * i + 2] = value; };
        btn(0, trig > 0.55f, bval(aTriggerTouch, h) || trig > 0.02f, trig);
        btn(1, sq > 0.55f, sq > 0.02f, sq);
        btn(2, false, false, 0);
        bool click = bval(aStickClick, h);
        btn(3, click, bval(aStickTouch, h), click ? 1 : 0);
        bool b1 = bval(aBtn1, h), b2 = bval(aBtn2, h);
        btn(4, b1, bval(aBtn1Touch, h), b1 ? 1 : 0);
        btn(5, b2, bval(aBtn2Touch, h), b2 ? 1 : 0);
        btn(6, false, bval(aRest, h), 0);
        XrVector2f st = vval(aStick, h);
        H[H_AXES + 2] = st.x;
        H[H_AXES + 3] = -st.y;
      }
    }
    if (stageOk && boundsOk) {
      XrSpaceLocation s{ XR_TYPE_SPACE_LOCATION };
      if (XR_SUCCEEDED(xrLocateSpace(stage, base, t, &s)) && poseValid(s.locationFlags)) {
        F[F_STAGE] = 1;
        putPose(F + F_STAGE + 1, s.pose);
        float w = bounds.width / 2, d = bounds.height / 2;
        double pts[8] = { -w, -d, w, -d, w, d, -w, d };
        F[F_STAGE + 8] = 4;
        for (int i = 0; i < 8; i++) F[F_STAGE + 9 + i] = pts[i];
      }
    }
  }

  void shutdown() {
    destroySwapchain();
    for (int i = 0; i < 2; i++) { if (grip[i]) xrDestroySpace(grip[i]); if (aim[i]) xrDestroySpace(aim[i]); }
    if (set) xrDestroyActionSet(set);
    if (stage) xrDestroySpace(stage);
    if (viewSpace) xrDestroySpace(viewSpace);
    if (base) xrDestroySpace(base);
    if (session) xrDestroySession(session);
    if (inst) xrDestroyInstance(inst);
    session = XR_NULL_HANDLE; inst = XR_NULL_HANDLE;
  }
};

// ---------------------------------------------------------------- the platform for the core
class AndroidHost : public Host {
 public:
  android_app* app = nullptr;
  Headset xr_;
  Sound sound;
  std::string storage, ua;
  void log(int level, const std::string& text) override { logLine(level, text); }
  std::string storageFile() override { return storage; }
  std::string userAgent() override { return ua; }
  bool readAsset(const std::string& name, std::vector<uint8_t>& out) override {
    AAsset* a = AAssetManager_open(app->activity->assetManager, name.c_str(), AASSET_MODE_BUFFER);
    if (!a) return false;
    size_t n = (size_t)AAsset_getLength(a);
    out.resize(n);
    int got = AAsset_read(a, out.data(), n);
    AAsset_close(a);
    return got == (int)n;
  }
  XrHost* xr() override { return &xr_; }
  bool startAudio(AudioEngine* engine, int* rate) override {
    std::lock_guard<std::mutex> g(sound.m);
    if (!engine) {
      if (!sound.stream && !sound.openLocked()) return false;
      *rate = AAudioStream_getSampleRate(sound.stream);
      sound.rate = *rate;
      return true;
    }
    sound.engine = engine;
    sound.startLocked();
    return true;
  }
  void pauseAudio(bool p) override { sound.pause(p); }
  v8::Isolate* newIsolate() override { return newV8Isolate(); }
  void disposeIsolate(v8::Isolate* iso) override { iso->Dispose(); }
  void pump(v8::Isolate* iso) override { while (v8::platform::PumpMessageLoop(gPlatform.get(), iso, v8::platform::MessageLoopBehavior::kDoNotWait)) {} }
};

struct App {
  android_app* app = nullptr;
  bool resumed = false, destroy = false;
};

void onCmd(android_app* app, int32_t cmd) {
  auto* a = static_cast<App*>(app->userData);
  switch (cmd) {
    case APP_CMD_RESUME: a->resumed = true; say(1, "android: resumed"); break;
    case APP_CMD_PAUSE: a->resumed = false; say(1, "android: paused"); break;
    case APP_CMD_DESTROY: a->destroy = true; say(1, "android: destroyed"); break;
    default: break;
  }
}

std::string prop(const char* k) { char v[PROP_VALUE_MAX] = ""; __system_property_get(k, v); return v; }
std::string text(AndroidHost& h, const char* name) { std::vector<uint8_t> d; if (!h.readAsset(name, d)) { say(3, "assets: %s missing", name); return ""; } return std::string(d.begin(), d.end()); }

}  // namespace

void android_main(android_app* app) {
  App A;
  A.app = app;
  app->userData = &A;
  app->onAppCmd = onCmd;
  std::string ext = app->activity->externalDataPath ? app->activity->externalDataPath : "";
  if (!ext.empty()) {
    mkdir(ext.c_str(), 0770);
    gLogFile = fopen((ext + "/shell-log.txt").c_str(), "w");
  }
  auto* host = new AndroidHost();
  AndroidHost& H = *host;
  H.app = app;
  H.storage = std::string(app->activity->internalDataPath ? app->activity->internalDataPath : ".") + "/storage.bin";
  mkdir(app->activity->internalDataPath, 0770);
  std::string model = prop("ro.product.model");
  H.ua = "Mozilla/5.0 (Linux; Android " + prop("ro.build.version.release") + "; " + (model.empty() ? "Quest" : model) + ") SquashVRShell/0.1 VR";
  say(1, "shell: starting on %s (%s), Android %s", model.c_str(), prop("ro.product.device").c_str(), prop("ro.build.version.release").c_str());

  // ---- GL (EGL, an ES 3 context; the eyes' images come from OpenXR)
  EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  eglInitialize(dpy, nullptr, nullptr);
  EGLint cfgAttr[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
                       EGL_ALPHA_SIZE, 8, EGL_DEPTH_SIZE, 0, EGL_STENCIL_SIZE, 0, EGL_SAMPLES, 0, EGL_NONE };
  EGLConfig cfg = nullptr;
  EGLint nc = 0;
  eglChooseConfig(dpy, cfgAttr, &cfg, 1, &nc);
  EGLint ctxAttr[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
  EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctxAttr);
  EGLint pbAttr[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
  EGLSurface pb = eglCreatePbufferSurface(dpy, cfg, pbAttr);
  if (!ctx || !eglMakeCurrent(dpy, pb, pb, ctx)) { say(3, "egl: no GL context (0x%x)", eglGetError()); ANativeActivity_finish(app->activity); return; }

  // ---- the headset's instance (the game asks at once whether VR is there)
  bool xrOk = H.xr_.init(app);
  if (!xrOk) say(3, "openxr: no headset");

  // ---- V8 and the game
  H.readAsset("v8/snapshot_blob.bin", gSnapshot);
  gBlob.data = reinterpret_cast<const char*>(gSnapshot.data());
  gBlob.raw_size = (int)gSnapshot.size();
  if (!gSnapshot.empty()) v8::V8::SetSnapshotDataBlob(&gBlob);
  else say(3, "v8: no startup snapshot in the app");
  v8::V8::InitializeICU();
  gPlatform = v8::platform::NewDefaultPlatform();
  v8::V8::InitializePlatform(gPlatform.get());
  v8::V8::Initialize();
  say(1, "v8: %s", v8::V8::GetVersion());
  v8::Isolate* iso = newV8Isolate();
  {
    v8::Locker lock(iso);
    v8::Isolate::Scope is(iso);
    auto* rt = new Runtime(host, iso);
    H.xr_.rt = rt;
    double t0 = nowMs();
    bool ok;
    {
      v8::HandleScope hs(iso);
      ok = rt->start(text(H, "js/prelude.js"), text(H, "js/worker_prelude.js"), text(H, "game.js"));
    }
    say(ok ? 1 : 3, "shell: the game %s in %.0f ms", ok ? "started" : "failed to start", nowMs() - t0);

    bool entered = false;
    double lastRaf = 0, lastStat = nowMs();
    long lastFrames = 0;
    while (!A.destroy && !H.xr_.quit) {
      // Android's events: wait while nothing runs, else just look
      int events;
      android_poll_source* src;
      int timeout = (H.xr_.running || !A.resumed) ? 0 : 5;
      if (!A.resumed && !H.xr_.running) timeout = 50;
      while (ALooper_pollOnce(timeout, nullptr, &events, reinterpret_cast<void**>(&src)) >= 0) {
        if (src) src->process(app, src);
        if (A.destroy) break;
        timeout = 0;
      }
      if (A.destroy) break;
      if (xrOk && A.resumed && !H.xr_.session) {
        if (!H.xr_.createSession(dpy, cfg, ctx)) { say(3, "openxr: no session"); xrOk = false; }
      }
      if (H.xr_.session) H.xr_.pollEvents();
      if (H.xr_.running) H.xr_.sampleMetrics(nowMs());
      {
        v8::HandleScope hs(iso);
        if (H.xr_.running) {
          H.xr_.frame();
        } else {
          rt->tick();
        }
        // before the page's session: its own frames (a little), and its Enter VR pressed once it is ready
        if (!H.xr_.pageActive) {
          double now = nowMs();
          if (now - lastRaf > 33) { lastRaf = now; rt->raf(now); }
          if (!entered && H.xr_.running) { entered = rt->autoEnter(); if (entered) say(1, "shell: Enter VR pressed (%s)", rt->status().c_str()); }
        }
      }
      double now = nowMs();
      if (now - lastStat > 10000) {
        Headset& X = H.xr_;
        say(1, "shell: %.1f frames/s at %.0f Hz, %ld missed; the game's frame %.2f ms on average, %.2f at most (%ld drawn); %d audio nodes, %d errors%s",
             (X.frames - lastFrames) * 1000.0 / (now - lastStat), X.session ? X.rate() : 0.f, X.late, X.pageMsN ? X.pageMsSum / X.pageMsN : 0.0, X.pageMsMax,
             X.pageFrames, rt->audio ? rt->audio->liveNodes() : 0, rt->errors(), X.metricsText().c_str());
        X.late = 0; X.pageMsSum = 0; X.pageMsMax = 0; X.pageMsN = 0;
        lastStat = now; lastFrames = X.frames;
      }
    }
    say(1, "shell: closing");
    H.sound.close();
    {
      v8::HandleScope hs(iso);
      delete rt;
    }
  }
  iso->Dispose();
  H.xr_.shutdown();
  eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  eglDestroySurface(dpy, pb);
  eglDestroyContext(dpy, ctx);
  eglTerminate(dpy);
  if (gLogFile) { fclose(gLogFile); gLogFile = nullptr; }
  ANativeActivity_finish(app->activity);
  // native_app_glue: keep handling events until Android destroys the activity
  while (!A.destroy) {
    int events;
    android_poll_source* src;
    if (ALooper_pollOnce(100, nullptr, &events, reinterpret_cast<void**>(&src)) >= 0 && src) src->process(app, src);
  }
  // V8 starts once a process: the next launch gets a fresh one
  exit(0);
}
