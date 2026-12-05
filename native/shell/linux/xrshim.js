// Squash VR native shell, Linux test build: the tests' headset (test/xrmock.js in the game's repository) for the
// shell. The same window.__xr and window.__xrStep(n) the browser tests use, but the session, the reference spaces and
// the layer are the shell's own (the simulated headset of linux/harness.cpp): each step fills the shell's frame data
// from the test's head and hands and runs the session's frame, as the headset's frame loop does.
(() => {
  const st = window.__xr = {
    head: { p: { x: 0, y: 1.7, z: 0 }, q: { x: 0, y: 0, z: 0, w: 1 } },
    hands: {
      left: { p: { x: -0.25, y: 1.1, z: -0.3 }, q: { x: 0, y: 0, z: 0, w: 1 }, btn: [false, false, false, false, false, false], ax: [0, 0] },
      right: { p: { x: 0.25, y: 1.1, z: -0.3 }, q: { x: 0, y: 0, z: 0, w: 1 }, btn: [false, false, false, false, false, false], ax: [0, 0] },
    },
    bounds: null, time: 0, frames: 0, fps: 90,
    get session() { return __shell.session(); },
  };
  window.__xrStep = (n = 1) => {
    for (let k = 0; k < n; k++) {
      const s = __shell.session();
      if (!s) return;
      st.fps = s.frameRate || st.fps;
      st.time += 1000 / st.fps; st.frames++;
      __shell.testFrame(st);
      __shell.xrFrame(st.time);
    }
  };
})();
