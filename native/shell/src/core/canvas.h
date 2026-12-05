// Squash VR native shell: the page's 2D canvases (the menus, the wall boxes, the labels) on PlutoVG, with the Inter
// fonts that come with the shell.
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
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
  // the same into `out` as it was left by the last call for this canvas and size: only rows that differ are written,
  // and [*y0, *y1] are the rows that changed (*y0 > *y1: none). With keep false every row is written (and counted).
  bool rgbaUpdate(int id, bool premultiplied, bool flipY, std::vector<uint8_t>& out, bool keep, int* w, int* h, int* y0, int* y1);
  // the pixels last sent from a canvas to a texture (by the texture's GL name), so that the next upload of the same
  // canvas sends only the rows that changed (a hover on the menu changes two buttons, not the 1024 x 1154 panel)
  struct TexCopy { int canvas = 0, w = 0, h = 0, ifmt = 0; bool premul = false, flip = false; uint64_t epoch = 0; std::vector<uint8_t> px; };
  std::unordered_map<unsigned, TexCopy> texCopies;
  uint64_t texEpoch = 1;      // raised by any other change to a texture's pixels: the copies are then not trusted
  plutovg_font_face* face(int i);
  // filled text, drawn once into a small image and then copied: the menus draw the same labels again on every redraw
  // (a hover), and building and filling the glyph outlines each time was most of a redraw's time. Kept while the
  // text, font, size, colour, scale and the position's fraction of a pixel (to 1/4) are the same.
  struct TextImage { plutovg_surface* s = nullptr; int ox = 0, oy = 0, w = 0, h = 0; size_t bytes = 0; uint64_t used = 0; };
  const TextImage* textImage(const std::string& key, plutovg_font_face* face, float size, float spacing, const std::string& text,
                             float kx, float ky, float fx, float fy, const double* rgba);
  std::map<int, std::unique_ptr<Canvas2D>> items;
  int next = 1;
 private:
  Runtime* rt_;
  std::vector<plutovg_font_face*> faces_;
  bool loaded_ = false;
  std::unordered_map<std::string, TextImage> text_;
  size_t textBytes_ = 0;
  uint64_t textTick_ = 0;
};

}  // namespace shell
