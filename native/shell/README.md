# Squash VR: native shell (test)

The game as a Quest app of its own, instead of a page in the Quest Browser: the same JavaScript, unchanged
(`squash-vr.html`'s script), run by V8 inside a small native program that gives it what the browser gave it.
The point: the refresh rates the headset offers apps (above 120 Hz on Quest 3) without developer mode, and an app
that can go on the Horizon store.

| The game uses (in the browser) | The shell gives it with |
| --- | --- |
| JavaScript | V8 10 with its JIT (`v8-android-jit`) |
| WebXR (session, poses, controllers, refresh rate, foveation, room) | OpenXR (Khronos loader; Meta's runtime) |
| WebGL 2 | OpenGL ES 3, call for call (`src/core/gl_bind.cpp`) |
| 2D canvas (menus, wall boxes, labels) | PlutoVG, with the Inter font (`src/core/canvas.cpp`); each label drawn once, then copied |
| Web Audio (voice, ball, reverb, 3D sound) | the shell's own mixer, on AAudio (`src/core/audio.cpp`) |
| decodeAudioData (Ogg Opus) | libopus |
| a Worker, timers, localStorage | threads, the frame loop, a file |

`js/prelude.js` is the browser the game expects, built on the native functions; nothing in the game is changed.

## Files

- `src/core/`: the shell itself (shared by the app and the tests): runtime, WebGL, canvas, sound.
- `js/`: the page's and the worker's browser (`prelude.js`, `worker_prelude.js`).
- `android/`: the Quest app: OpenXR, EGL, AAudio, the manifest, `CMakeLists.txt`.
- `linux/`: the test build: the same core as a Node addon on Mesa's OpenGL ES, with a simulated headset; it runs the
  game's own test suites (`test/*_e2e.mjs`) unchanged, in the shell instead of Chromium (`fakepw.cjs`).
- `tools/`: `fetch_deps.sh` (dependencies, pinned; the Inter font from Ubuntu's `fonts-inter`), `build_android.sh` (the APK), `build_linux.sh`, `game_js.mjs`.
- `.github/workflows/native-shell.yml` (at the repository's root) builds the APK on every push to `native-shell`
  and puts it on the `native-test` release.

## Installing the test build

Download `squashvr-native-test.apk` from the `native-test` release, then install it with SideQuest or
`adb install -r squashvr-native-test.apk` (the headset in developer mode for installing only: the app itself runs
without it). It is under Apps → Unknown sources, as "Squash VR (native test)". It enters VR at once.

It is signed with a throwaway test key (`android/test-key.p12.b64`, its password in `tools/build_android.sh`): for
testing only. A store build needs a real key, kept out of the repository.

The app writes a log to `Android/data/com.clavelseb.squashvr/files/shell-log.txt` (also in `adb logcat -s SquashVR`):
the headset's refresh rates, the frame rate reached, errors. Every 10 s a line gives the frames per second, the
missed frames, the game's own time per frame and, from the headset itself (`XR_META_performance_metrics`), the app's
GPU and CPU time per frame and how busy the GPU and CPU are: at 207 Hz a frame has 4.8 ms, at 180 Hz 5.6 ms, at
144 Hz 6.9 ms.

## What has been tested

On a Quest 3 (Horizon OS runtime 210): the app runs. The headset offers 72, 80, 90, 96, 100, 120, 144, 180, 200 and
207 Hz (150 and 240 are refused). 120, 144 and 180 Hz hold (a few frames missed in 10 s); 207 Hz gives about 195
frames/s, 5 % missed. The limit is the GPU: 93 % busy at 207 Hz, the game's drawing 3.7 ms of the 4.8 ms a frame has,
the rest the headset's compositor; the game's own code takes under 1 ms a frame. Since the second test the stronger
foveation the game asks for above 125 Hz is given (it was the same level as below 125 Hz).

The menu was slow to answer the pointer: each hover redraws the whole 1024 × 1154 panel, which took about 26 ms to
draw and 18 ms to send to the GPU here, more on the headset. Now about 4 ms and 1.5 ms: labels are drawn once and then
copied, PlutoVG is built with `-O3`, and only the rows that changed are sent.

On Linux (Mesa's OpenGL ES):

- The game's own suites, unchanged, in the shell instead of Chromium: menu (50 checks), beginner (79), coach,
  deception, coach moves (28), fight (110), voice (the whole Ogg Opus recording decoded by the shell): all pass.
  Not run: voice_space (it measures the sound with Web Audio nodes the game itself never uses).
- Pictures: the court, the walls' boxes, the coach, the menu drawn by the shell against the browser's, the same
  scene: the same to within a few pixels' antialiasing (menus: Inter in both).
- The 3D sound: a sound 2 m to the left: 11 dB more in the left ear, 0.65 ms ahead; 2 m ahead: both ears equal; 8 m
  away: 10 dB quieter; the court's echo decays as its impulse response; nodes let go of are freed.
- The game's logic: 0.13 ms a frame in the shell (0.34 ms in Chrome) during a rally; it draws with about 370 WebGL
  calls (42 draws) a frame.

## Testing here (Linux)

    tools/fetch_deps.sh ../deps
    tools/build_linux.sh ../deps
    node --require ./linux/pw-preload.cjs <the game>/test/menu_e2e.mjs     # a game suite, in the shell
