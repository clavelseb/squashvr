// Squash VR native shell: the mixer behind the page's Web Audio. The page's nodes (gain, panner, biquad filter,
// oscillator, buffer source, convolver, compressor) are rebuilt here and rendered on the sound output's own thread,
// in blocks of 128 frames as Web Audio does. The page's calls reach the mixer as commands, applied at the start of
// the next block, so neither side waits for the other.
#pragma once
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace shell {

class Runtime;
constexpr int BLOCK = 128;

struct AudioBuf {          // an AudioBuffer's samples (each channel shared with the page as a Float32Array)
  std::vector<std::shared_ptr<std::vector<float>>> ch;
  double rate = 48000;
  size_t length() const { return ch.empty() ? 0 : ch[0]->size(); }
};

// decoding: an Ogg Opus file to float samples at `rate` (8, 12, 16, 24 or 48 kHz; others: 48 kHz)
std::shared_ptr<AudioBuf> decodeOggOpus(const uint8_t* data, size_t len, int rate, std::string* err);

enum NodeKind { K_DEST = 0, K_GAIN = 1, K_PANNER = 2, K_BIQUAD = 3, K_OSC = 4, K_SRC = 5, K_COMP = 6, K_CONV = 7, K_LISTENER = 8 };

struct Node;
class AudioEngine {
 public:
  explicit AudioEngine(int sampleRate);
  ~AudioEngine();
  const int rate;
  // ---- the page's side (its thread)
  int newNode(int kind);
  void connect(int a, int b);
  void disconnect(int a, int b);                 // b < 0: from everything
  void param(int node, int idx, int op, double t, double v, double tc);
  void set(int node, int prop, double v, std::shared_ptr<AudioBuf> buf = nullptr);
  void start(int node, double when, double offset, double duration);
  void stop(int node, double when);
  void release(int node);                        // the page no longer holds it
  double time() const { return time_.load(); }
  void deliver(Runtime* rt);                     // 'ended' events, on the page's thread
  std::map<int, std::shared_ptr<AudioBuf>> buffers;
  int nextBuf = 1;
  // ---- the output's side
  void render(float* interleaved, int frames);   // stereo
  int liveNodes() const { return nNodes_.load(); }

 private:
  struct Cmd { int op, node, a; double t, v, w; std::shared_ptr<AudioBuf> buf; Node* fresh; };
  void push(Cmd c);
  void apply(const Cmd& c);
  void block();
  void pull(Node* n);
  void collect();
  void remove(Node* n);
  std::mutex cm_;
  std::vector<Cmd> cmds_, work_;
  std::atomic<int> nextId_{1};
  std::atomic<double> time_{0};
  std::atomic<int> nNodes_{0};
  std::mutex em_;
  std::vector<int> ended_;
  // the output thread's own
  std::map<int, Node*> nodes_;
  Node* dest_ = nullptr;
  Node* listener_ = nullptr;
  uint64_t q_ = 0;            // blocks rendered
  float out_[2][BLOCK];
  int outPos_ = BLOCK;
  friend struct Node;
  friend struct PannerNode;
  friend struct SrcNode;
  friend struct OscNode;
};

}  // namespace shell
