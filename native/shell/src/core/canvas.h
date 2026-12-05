// Squash VR native shell: the page's 2D canvases (the menus, the wall boxes, the labels) on PlutoVG, with the Inter
// fonts that come with the shell.
#pragma once
#include <map>
#include <memory>
#include <string>
#include <vector>

struct plutovg_surface;
struct plutovg_canvas;
struct plutovg_font_face;

namespace shell {

class Runtime;

struct Canvas2D {
  plutovg_surface* surface = nullptr;
  plutovg_canvas* canvas = nullptr;
  int w = 0, h = 0;
  ~Canvas2D();
  void resize(int w, int h);
};

class CanvasStore {
 public:
  explicit CanvasStore(Runtime* rt);
  ~CanvasStore();
  int create(int w, int h);
  Canvas2D* get(int id) { auto it = items.find(id); return it == items.end() ? nullptr : it->second.get(); }
  void destroy(int id) { items.erase(id); }
  // the pixels as RGBA bytes, rows from the top (flipY: from the bottom); premultiplied or not
  bool rgba(int id, bool premultiplied, bool flipY, std::vector<uint8_t>& out, int* w, int* h);
  plutovg_font_face* face(int i);
  std::map<int, std::unique_ptr<Canvas2D>> items;
  int next = 1;
 private:
  Runtime* rt_;
  std::vector<plutovg_font_face*> faces_;
  bool loaded_ = false;
};

}  // namespace shell
