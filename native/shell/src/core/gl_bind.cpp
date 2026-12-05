// Squash VR native shell: WebGL 2 on OpenGL ES 3. The page's objects carry the GL names themselves (js/prelude.js);
// the XR layer's framebuffer is -1, the platform's (the eyes' swapchain image this frame), and the page's own canvas
// (framebuffer null) is the platform's default framebuffer.
#include "shell.h"
#include "canvas.h"
#include <GLES3/gl3.h>
#include <cstring>
#include <set>

namespace shell {

#define GA v8::Isolate* iso = a.GetIsolate(); (void)iso
static GLuint U(const Args& a, int i) { return (GLuint)num(a, i); }
static GLint I(const Args& a, int i) { return (GLint)inum(a, i); }
static GLenum E(const Args& a, int i) { return (GLenum)num(a, i); }
static GLfloat F(const Args& a, int i) { return (GLfloat)num(a, i); }
static const void* ptr(const Args& a, int i) { return (const void*)(intptr_t)num(a, i); }

static std::set<std::string>* exts = nullptr;
static void glHasExt(const Args& a) {
  GA;
  if (!exts) {
    exts = new std::set<std::string>();
    GLint n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; i++) { const GLubyte* s = glGetStringi(GL_EXTENSIONS, i); if (s) exts->insert((const char*)s); }
  }
  a.GetReturnValue().Set(exts->count(str(iso, a[0])) > 0);
}
static void glGetError_(const Args& a) { a.GetReturnValue().Set((int)glGetError()); }
static void glGetParameter_(const Args& a) {
  GA;
  GLenum p = E(a, 0);
  switch (p) {
    case GL_VENDOR: case GL_RENDERER: case GL_VERSION: case GL_SHADING_LANGUAGE_VERSION: {
      const GLubyte* s = glGetString(p);
      std::string v = s ? (const char*)s : "";
      if (p == GL_VERSION) v = "WebGL 2.0 (" + v + ")";
      if (p == GL_SHADING_LANGUAGE_VERSION) v = "WebGL GLSL ES 3.00 (" + v + ")";
      a.GetReturnValue().Set(v8str(iso, v));
      return;
    }
    case GL_VIEWPORT: case GL_SCISSOR_BOX: {
      GLint v[4] = { 0, 0, 0, 0 };
      glGetIntegerv(p, v);
      auto ab = v8::ArrayBuffer::New(iso, 16);
      memcpy(ab->GetBackingStore()->Data(), v, 16);
      a.GetReturnValue().Set(v8::Int32Array::New(ab, 0, 4));
      return;
    }
    case 0x84FF: case GL_DEPTH_CLEAR_VALUE: case GL_LINE_WIDTH: case GL_POLYGON_OFFSET_FACTOR: case GL_POLYGON_OFFSET_UNITS: {
      GLfloat f = 0;
      glGetFloatv(p, &f);
      a.GetReturnValue().Set((double)f);
      return;
    }
    default: {
      GLint v = 0;
      glGetIntegerv(p, &v);
      a.GetReturnValue().Set(v);
    }
  }
}
static void glCreate(const Args& a) {
  GLuint n = 0;
  switch (inum(a, 0)) {
    case 0: glGenBuffers(1, &n); break;
    case 1: glGenTextures(1, &n); break;
    case 3: n = glCreateProgram(); break;
    case 4: glGenVertexArrays(1, &n); break;
    case 5: glGenFramebuffers(1, &n); break;
    case 6: glGenRenderbuffers(1, &n); break;
  }
  a.GetReturnValue().Set((double)n);
}
static void glDelete(const Args& a) {
  GLuint n = U(a, 1);
  if (!n || num(a, 1) < 0) return;
  switch (inum(a, 0)) {
    case 0: glDeleteBuffers(1, &n); break;
    case 1: { glDeleteTextures(1, &n); auto* cs = Runtime::from(a.GetIsolate())->canvas.get(); cs->texCopies.erase(n); cs->texEpoch++; break; }
    case 2: glDeleteShader(n); break;
    case 3: glDeleteProgram(n); break;
    case 4: glDeleteVertexArrays(1, &n); break;
    case 5: glDeleteFramebuffers(1, &n); break;
    case 6: glDeleteRenderbuffers(1, &n); break;
  }
}
static void glBindBuffer_(const Args& a) { glBindBuffer(E(a, 0), U(a, 1)); }
static void glBufferData_(const Args& a) {
  Bytes b = bytes(a[2]);
  if (b.data) glBufferData(E(a, 0), (GLsizeiptr)b.len, b.data, E(a, 3));
  else glBufferData(E(a, 0), (GLsizeiptr)num(a, 1), nullptr, E(a, 3));
}
static void glBufferSubData_(const Args& a) { Bytes b = bytes(a[2]); if (b.data) glBufferSubData(E(a, 0), (GLintptr)num(a, 1), (GLsizeiptr)b.len, b.data); }
static void glActiveTexture_(const Args& a) { glActiveTexture(E(a, 0)); }
static void glBindTexture_(const Args& a) { glBindTexture(E(a, 0), U(a, 1)); }
static void glTexParameteri_(const Args& a) { glTexParameteri(E(a, 0), E(a, 1), I(a, 2)); }
static void glTexParameterf_(const Args& a) { glTexParameterf(E(a, 0), E(a, 1), F(a, 2)); }
static void glGenerateMipmap_(const Args& a) { glGenerateMipmap(E(a, 0)); }
static void glPixelStorei_(const Args& a) { glPixelStorei(E(a, 0), I(a, 1)); }
static void glTexImage2D_(const Args& a) {
  Runtime::from(a.GetIsolate())->canvas->texEpoch++;
  Bytes b = bytes(a[8]);
  glTexImage2D(E(a, 0), I(a, 1), I(a, 2), I(a, 3), I(a, 4), I(a, 5), E(a, 6), E(a, 7), b.data);
}
static void glTexSubImage2D_(const Args& a) {
  Runtime::from(a.GetIsolate())->canvas->texEpoch++;
  Bytes b = bytes(a[8]);
  glTexSubImage2D(E(a, 0), I(a, 1), I(a, 2), I(a, 3), I(a, 4), I(a, 5), E(a, 6), E(a, 7), b.data);
}
// a 2D canvas as a texture (RGBA bytes; the page's premultiply and flip settings). The menu sends its whole panel
// again after each redraw, a hover included: when the texture last got this same canvas at this size (and nothing
// else changed a texture's pixels since), only the rows that differ are sent, and nothing when none do.
static void glTexImageCanvas(const Args& a) {
  Runtime* rt = Runtime::from(a.GetIsolate());
  CanvasStore* cs = rt->canvas.get();
  GLenum target = E(a, 0), format = E(a, 3), type = E(a, 4);
  GLint level = I(a, 1), ifmt = I(a, 2);
  int id = inum(a, 5), w = 0, h = 0, y0 = 0, y1 = -1;
  bool premul = inum(a, 6) != 0, flip = inum(a, 7) != 0;
  GLint align = 4;
  glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  GLint bound = 0;
  if (target == GL_TEXTURE_2D && level == 0 && format == GL_RGBA && type == GL_UNSIGNED_BYTE) glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
  if (bound) {
    CanvasStore::TexCopy& tc = cs->texCopies[(unsigned)bound];
    Canvas2D* c = cs->get(id);
    bool same = c && tc.canvas == id && tc.w == c->w && tc.h == c->h && tc.ifmt == ifmt && tc.premul == premul && tc.flip == flip &&
                tc.epoch == cs->texEpoch;
    if (!cs->rgbaUpdate(id, premul, flip, tc.px, same, &w, &h, &y0, &y1)) { cs->texCopies.erase((unsigned)bound); glPixelStorei(GL_UNPACK_ALIGNMENT, align); return; }
    if (!same) glTexImage2D(target, 0, ifmt, w, h, 0, format, type, tc.px.data());
    else if (y1 >= y0) glTexSubImage2D(target, 0, 0, y0, w, y1 - y0 + 1, format, type, tc.px.data() + (size_t)y0 * w * 4);
    tc.canvas = id; tc.w = w; tc.h = h; tc.ifmt = ifmt; tc.premul = premul; tc.flip = flip; tc.epoch = cs->texEpoch;
  } else {
    cs->texEpoch++;
    std::vector<uint8_t> px;
    if (cs->rgba(id, premul, flip, px, &w, &h)) glTexImage2D(target, level, ifmt, w, h, 0, format, type, px.data());
  }
  glPixelStorei(GL_UNPACK_ALIGNMENT, align);
}
static void glTexSubImageCanvas(const Args& a) {
  Runtime* rt = Runtime::from(a.GetIsolate());
  rt->canvas->texEpoch++;
  std::vector<uint8_t> px;
  int w = 0, h = 0;
  if (!rt->canvas->rgba(inum(a, 4), inum(a, 5) != 0, inum(a, 6) != 0, px, &w, &h)) return;
  glTexSubImage2D(E(a, 0), I(a, 1), I(a, 2), I(a, 3), w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
}
static void glCreateShader_(const Args& a) { a.GetReturnValue().Set((double)glCreateShader(E(a, 0))); }
static void glShaderSource_(const Args& a) {
  GA;
  std::string s = str(iso, a[1]);
  const char* p = s.c_str();
  GLint len = (GLint)s.size();
  glShaderSource(U(a, 0), 1, &p, &len);
}
static void glCompileShader_(const Args& a) { glCompileShader(U(a, 0)); }
static void glGetShaderParameter_(const Args& a) {
  GLint v = 0;
  GLenum p = E(a, 1);
  glGetShaderiv(U(a, 0), p, &v);
  if (p == GL_COMPILE_STATUS || p == GL_DELETE_STATUS) a.GetReturnValue().Set(v != 0); else a.GetReturnValue().Set(v);
}
static void glGetShaderInfoLog_(const Args& a) {
  GA;
  GLint n = 0;
  glGetShaderiv(U(a, 0), GL_INFO_LOG_LENGTH, &n);
  std::string s(n > 0 ? n : 0, '\0');
  if (n > 0) glGetShaderInfoLog(U(a, 0), n, nullptr, &s[0]);
  while (!s.empty() && s.back() == 0) s.pop_back();
  a.GetReturnValue().Set(v8str(iso, s));
}
static void glAttachShader_(const Args& a) { glAttachShader(U(a, 0), U(a, 1)); }
static void glDetachShader_(const Args& a) { glDetachShader(U(a, 0), U(a, 1)); }
static void glBindAttribLocation_(const Args& a) { GA; glBindAttribLocation(U(a, 0), U(a, 1), str(iso, a[2]).c_str()); }
static void glLinkProgram_(const Args& a) { glLinkProgram(U(a, 0)); }
static void glGetProgramParameter_(const Args& a) {
  GLint v = 0;
  GLenum p = E(a, 1);
  glGetProgramiv(U(a, 0), p, &v);
  if (p == GL_LINK_STATUS || p == GL_DELETE_STATUS || p == GL_VALIDATE_STATUS) a.GetReturnValue().Set(v != 0); else a.GetReturnValue().Set(v);
}
static void glGetProgramInfoLog_(const Args& a) {
  GA;
  GLint n = 0;
  glGetProgramiv(U(a, 0), GL_INFO_LOG_LENGTH, &n);
  std::string s(n > 0 ? n : 0, '\0');
  if (n > 0) glGetProgramInfoLog(U(a, 0), n, nullptr, &s[0]);
  while (!s.empty() && s.back() == 0) s.pop_back();
  a.GetReturnValue().Set(v8str(iso, s));
}
static void glUseProgram_(const Args& a) { glUseProgram(U(a, 0)); }
static void glGetUniformLocation_(const Args& a) { GA; a.GetReturnValue().Set(glGetUniformLocation(U(a, 0), str(iso, a[1]).c_str())); }
static void glGetAttribLocation_(const Args& a) { GA; a.GetReturnValue().Set(glGetAttribLocation(U(a, 0), str(iso, a[1]).c_str())); }
static void active(const Args& a, bool uniform) {
  GA;
  GLuint p = U(a, 0);
  GLint maxLen = 0, n = 0;
  glGetProgramiv(p, uniform ? GL_ACTIVE_UNIFORMS : GL_ACTIVE_ATTRIBUTES, &n);
  if (inum(a, 1) < 0 || inum(a, 1) >= n) return;
  glGetProgramiv(p, uniform ? GL_ACTIVE_UNIFORM_MAX_LENGTH : GL_ACTIVE_ATTRIBUTE_MAX_LENGTH, &maxLen);
  std::vector<char> name(maxLen + 1, 0);
  GLint size = 0; GLenum type = 0; GLsizei len = 0;
  if (uniform) glGetActiveUniform(p, U(a, 1), maxLen + 1, &len, &size, &type, name.data());
  else glGetActiveAttrib(p, U(a, 1), maxLen + 1, &len, &size, &type, name.data());
  auto ctx = iso->GetCurrentContext();
  auto r = v8::Array::New(iso, 3);
  r->Set(ctx, 0, v8str(iso, std::string(name.data(), len))).Check();
  r->Set(ctx, 1, v8::Integer::New(iso, size)).Check();
  r->Set(ctx, 2, v8::Integer::New(iso, (int)type)).Check();
  a.GetReturnValue().Set(r);
}
static void glGetActiveUniform_(const Args& a) { active(a, true); }
static void glGetActiveAttrib_(const Args& a) { active(a, false); }
static void glGetUniformBlockIndex_(const Args& a) { GA; a.GetReturnValue().Set((double)glGetUniformBlockIndex(U(a, 0), str(iso, a[1]).c_str())); }
static void glUniformBlockBinding_(const Args& a) { glUniformBlockBinding(U(a, 0), U(a, 1), U(a, 2)); }
static void glUniformF(const Args& a) {
  GLint l = I(a, 0);
  switch (inum(a, 1)) {
    case 1: glUniform1f(l, F(a, 2)); break;
    case 2: glUniform2f(l, F(a, 2), F(a, 3)); break;
    case 3: glUniform3f(l, F(a, 2), F(a, 3), F(a, 4)); break;
    case 4: glUniform4f(l, F(a, 2), F(a, 3), F(a, 4), F(a, 5)); break;
  }
}
static void glUniformI(const Args& a) {
  GLint l = I(a, 0);
  switch (inum(a, 1)) {
    case 1: glUniform1i(l, I(a, 2)); break;
    case 2: glUniform2i(l, I(a, 2), I(a, 3)); break;
    case 3: glUniform3i(l, I(a, 2), I(a, 3), I(a, 4)); break;
    case 4: glUniform4i(l, I(a, 2), I(a, 3), I(a, 4), I(a, 5)); break;
  }
}
static void glUniformFv(const Args& a) {
  Bytes b = bytes(a[2]);
  int n = inum(a, 1);
  if (!b.data || n < 1) return;
  GLsizei c = (GLsizei)(b.len / 4 / n);
  const GLfloat* v = (const GLfloat*)b.data;
  switch (n) { case 1: glUniform1fv(I(a, 0), c, v); break; case 2: glUniform2fv(I(a, 0), c, v); break; case 3: glUniform3fv(I(a, 0), c, v); break; case 4: glUniform4fv(I(a, 0), c, v); break; }
}
static void glUniformIv(const Args& a) {
  Bytes b = bytes(a[2]);
  int n = inum(a, 1);
  if (!b.data || n < 1) return;
  GLsizei c = (GLsizei)(b.len / 4 / n);
  const GLint* v = (const GLint*)b.data;
  switch (n) { case 1: glUniform1iv(I(a, 0), c, v); break; case 2: glUniform2iv(I(a, 0), c, v); break; case 3: glUniform3iv(I(a, 0), c, v); break; case 4: glUniform4iv(I(a, 0), c, v); break; }
}
static void glUniformMatrix(const Args& a) {
  Bytes b = bytes(a[3]);
  int n = inum(a, 1);
  if (!b.data || n < 2) return;
  GLsizei c = (GLsizei)(b.len / 4 / (n * n));
  GLboolean tr = inum(a, 2) ? GL_TRUE : GL_FALSE;
  const GLfloat* v = (const GLfloat*)b.data;
  switch (n) { case 2: glUniformMatrix2fv(I(a, 0), c, tr, v); break; case 3: glUniformMatrix3fv(I(a, 0), c, tr, v); break; case 4: glUniformMatrix4fv(I(a, 0), c, tr, v); break; }
}
static void glBindVertexArray_(const Args& a) { glBindVertexArray(U(a, 0)); }
static void glVertexAttribArray(const Args& a) { if (inum(a, 1)) glEnableVertexAttribArray(U(a, 0)); else glDisableVertexAttribArray(U(a, 0)); }
static void glVertexAttribPointer_(const Args& a) {
  if (inum(a, 6)) glVertexAttribIPointer(U(a, 0), I(a, 1), E(a, 2), I(a, 4), ptr(a, 5));
  else glVertexAttribPointer(U(a, 0), I(a, 1), E(a, 2), inum(a, 3) ? GL_TRUE : GL_FALSE, I(a, 4), ptr(a, 5));
}
static void glVertexAttribDivisor_(const Args& a) { glVertexAttribDivisor(U(a, 0), U(a, 1)); }
static void glVertexAttrib4f_(const Args& a) { glVertexAttrib4f(U(a, 0), F(a, 1), F(a, 2), F(a, 3), F(a, 4)); }
static void glDrawArrays_(const Args& a) {
  int n = inum(a, 3);
  if (n > 0) glDrawArraysInstanced(E(a, 0), I(a, 1), I(a, 2), n); else glDrawArrays(E(a, 0), I(a, 1), I(a, 2));
}
static void glDrawElements_(const Args& a) {
  int n = inum(a, 4);
  if (n > 0) glDrawElementsInstanced(E(a, 0), I(a, 1), E(a, 2), ptr(a, 3), n); else glDrawElements(E(a, 0), I(a, 1), E(a, 2), ptr(a, 3));
}
static void glEnable_(const Args& a) { if (inum(a, 1)) glEnable(E(a, 0)); else glDisable(E(a, 0)); }
static void glIsEnabled_(const Args& a) { a.GetReturnValue().Set(glIsEnabled(E(a, 0)) == GL_TRUE); }
static void glBlendFunc_(const Args& a) { glBlendFuncSeparate(E(a, 0), E(a, 1), E(a, 2), E(a, 3)); }
static void glBlendEquation_(const Args& a) { glBlendEquationSeparate(E(a, 0), E(a, 1)); }
static void glBlendColor_(const Args& a) { glBlendColor(F(a, 0), F(a, 1), F(a, 2), F(a, 3)); }
static void glDepthFunc_(const Args& a) { glDepthFunc(E(a, 0)); }
static void glDepthMask_(const Args& a) { glDepthMask(inum(a, 0) ? GL_TRUE : GL_FALSE); }
static void glDepthRange_(const Args& a) { glDepthRangef(F(a, 0), F(a, 1)); }
static void glColorMask_(const Args& a) { glColorMask(inum(a, 0) ? 1 : 0, inum(a, 1) ? 1 : 0, inum(a, 2) ? 1 : 0, inum(a, 3) ? 1 : 0); }
static void glCullFace_(const Args& a) { glCullFace(E(a, 0)); }
static void glFrontFace_(const Args& a) { glFrontFace(E(a, 0)); }
static void glLineWidth_(const Args& a) { glLineWidth(F(a, 0)); }
static void glPolygonOffset_(const Args& a) { glPolygonOffset(F(a, 0), F(a, 1)); }
static void glViewport_(const Args& a) { glViewport(I(a, 0), I(a, 1), I(a, 2), I(a, 3)); }
static void glScissor_(const Args& a) { glScissor(I(a, 0), I(a, 1), I(a, 2), I(a, 3)); }
static void glClearColor_(const Args& a) { glClearColor(F(a, 0), F(a, 1), F(a, 2), F(a, 3)); }
static void glClearDepth_(const Args& a) { glClearDepthf(F(a, 0)); }
static void glClearStencil_(const Args& a) { glClearStencil(I(a, 0)); }
static void glClear_(const Args& a) { glClear((GLbitfield)num(a, 0)); }
static void glFinish_(const Args&) { glFinish(); }
static void glFlush_(const Args&) { glFlush(); }
static void glBindFramebuffer_(const Args& a) {
  Runtime* rt = Runtime::from(a.GetIsolate());
  double f = num(a, 1);
  GLuint fb = f < 0 ? (rt->host->xr() ? rt->host->xr()->layerFbo() : 0) : f == 0 ? rt->host->defaultFbo() : (GLuint)f;
  glBindFramebuffer(E(a, 0), fb);
}
static void glFramebufferTexture2D_(const Args& a) { Runtime::from(a.GetIsolate())->canvas->texEpoch++; glFramebufferTexture2D(E(a, 0), E(a, 1), E(a, 2), U(a, 3), I(a, 4)); }
static void glBindRenderbuffer_(const Args& a) { glBindRenderbuffer(E(a, 0), U(a, 1)); }
static void glRenderbufferStorage_(const Args& a) {
  if (inum(a, 1) > 0) glRenderbufferStorageMultisample(E(a, 0), I(a, 1), E(a, 2), I(a, 3), I(a, 4));
  else glRenderbufferStorage(E(a, 0), E(a, 2), I(a, 3), I(a, 4));
}
static void glFramebufferRenderbuffer_(const Args& a) { glFramebufferRenderbuffer(E(a, 0), E(a, 1), E(a, 2), U(a, 3)); }
static void glCheckFramebufferStatus_(const Args& a) { a.GetReturnValue().Set((double)glCheckFramebufferStatus(E(a, 0))); }
static void glReadPixels_(const Args& a) { Bytes b = bytes(a[6]); if (b.data) glReadPixels(I(a, 0), I(a, 1), I(a, 2), I(a, 3), E(a, 4), E(a, 5), b.data); }

void installGL(v8::Isolate* iso, v8::Local<v8::Object> n) {
#define R(name, fn) setFn(iso, n, name, fn)
  R("glHasExt", glHasExt); R("glGetError", glGetError_); R("glGetParameter", glGetParameter_);
  R("glCreate", glCreate); R("glDelete", glDelete);
  R("glBindBuffer", glBindBuffer_); R("glBufferData", glBufferData_); R("glBufferSubData", glBufferSubData_);
  R("glActiveTexture", glActiveTexture_); R("glBindTexture", glBindTexture_); R("glTexParameteri", glTexParameteri_); R("glTexParameterf", glTexParameterf_);
  R("glGenerateMipmap", glGenerateMipmap_); R("glPixelStorei", glPixelStorei_);
  R("glTexImage2D", glTexImage2D_); R("glTexSubImage2D", glTexSubImage2D_); R("glTexImageCanvas", glTexImageCanvas); R("glTexSubImageCanvas", glTexSubImageCanvas);
  R("glCreateShader", glCreateShader_); R("glShaderSource", glShaderSource_); R("glCompileShader", glCompileShader_);
  R("glGetShaderParameter", glGetShaderParameter_); R("glGetShaderInfoLog", glGetShaderInfoLog_);
  R("glAttachShader", glAttachShader_); R("glDetachShader", glDetachShader_); R("glBindAttribLocation", glBindAttribLocation_);
  R("glLinkProgram", glLinkProgram_); R("glGetProgramParameter", glGetProgramParameter_); R("glGetProgramInfoLog", glGetProgramInfoLog_);
  R("glUseProgram", glUseProgram_); R("glGetUniformLocation", glGetUniformLocation_); R("glGetAttribLocation", glGetAttribLocation_);
  R("glGetActiveUniform", glGetActiveUniform_); R("glGetActiveAttrib", glGetActiveAttrib_);
  R("glGetUniformBlockIndex", glGetUniformBlockIndex_); R("glUniformBlockBinding", glUniformBlockBinding_);
  R("glUniformF", glUniformF); R("glUniformI", glUniformI); R("glUniformFv", glUniformFv); R("glUniformIv", glUniformIv); R("glUniformMatrix", glUniformMatrix);
  R("glBindVertexArray", glBindVertexArray_); R("glVertexAttribArray", glVertexAttribArray); R("glVertexAttribPointer", glVertexAttribPointer_);
  R("glVertexAttribDivisor", glVertexAttribDivisor_); R("glVertexAttrib4f", glVertexAttrib4f_);
  R("glDrawArrays", glDrawArrays_); R("glDrawElements", glDrawElements_);
  R("glEnable", glEnable_); R("glIsEnabled", glIsEnabled_); R("glBlendFunc", glBlendFunc_); R("glBlendEquation", glBlendEquation_); R("glBlendColor", glBlendColor_);
  R("glDepthFunc", glDepthFunc_); R("glDepthMask", glDepthMask_); R("glDepthRange", glDepthRange_); R("glColorMask", glColorMask_);
  R("glCullFace", glCullFace_); R("glFrontFace", glFrontFace_); R("glLineWidth", glLineWidth_); R("glPolygonOffset", glPolygonOffset_);
  R("glViewport", glViewport_); R("glScissor", glScissor_);
  R("glClearColor", glClearColor_); R("glClearDepth", glClearDepth_); R("glClearStencil", glClearStencil_); R("glClear", glClear_);
  R("glFinish", glFinish_); R("glFlush", glFlush_);
  R("glBindFramebuffer", glBindFramebuffer_); R("glFramebufferTexture2D", glFramebufferTexture2D_);
  R("glBindRenderbuffer", glBindRenderbuffer_); R("glRenderbufferStorage", glRenderbufferStorage_); R("glFramebufferRenderbuffer", glFramebufferRenderbuffer_);
  R("glCheckFramebufferStatus", glCheckFramebufferStatus_); R("glReadPixels", glReadPixels_);
#undef R
}

}  // namespace shell
