// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ANADOLOGIC
// p02-rx - Mali-400 OpenGL ES 2.0 renderer (EGL fbdev) for Mono8 camera frames.
#include "renderer.hpp"

#include <fcntl.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include <cmath>

#include "font_atlas.hpp"

namespace p02 {

namespace {

void log(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  std::fputs("p02-rx: ", stderr);
  std::vfprintf(stderr, fmt, ap);
  std::fputc('\n', stderr);
  va_end(ap);
}

// Native window type of the libMali fbdev backend.
struct fbdev_window {
  unsigned short width;
  unsigned short height;
};
fbdev_window g_win;

// Pixel coordinates (top-left origin) -> clip space. v_uv_a / v_uv_b are half a source line above
// and below v_uv, for the half-size pass. They are computed here because the Mali-400 fragment
// shader works in fp16: arithmetic on a texture coordinate there cannot address 1624 texels, a
// varying used directly can.
const char* kVsPixel = R"(
attribute vec2 a_pos;
attribute vec2 a_uv;
attribute vec4 a_col;
uniform vec2 u_screen;
uniform float u_dv;
varying vec2 v_uv;
varying vec2 v_uv_a;
varying vec2 v_uv_b;
varying vec4 v_col;
void main() {
  vec2 p = a_pos / u_screen * 2.0 - 1.0;
  gl_Position = vec4(p.x, -p.y, 0.0, 1.0);
  v_uv = a_uv;
  v_uv_a = a_uv + vec2(0.0, -u_dv);
  v_uv_b = a_uv + vec2(0.0, u_dv);
  v_col = a_col;
})";

// Mono8 buffer imported as ABGR8888: one texel = four pixels (R, G, B, A). The selector texture
// has one texel per pixel of the line, with 1.0 in the channel of that pixel; it is looked up with
// the same coordinate. Used at the source size: exactly one source pixel per fragment.
const char* kFsMono = R"(
precision mediump float;
uniform sampler2D u_tex;
uniform sampler2D u_sel;
varying vec2 v_uv;
void main() {
  float g = dot(texture2D(u_tex, v_uv), texture2D(u_sel, v_uv));
  gl_FragColor = vec4(g, g, g, 1.0);
})";

// Half size: one fragment = 2 x 2 source pixels. The selector has 0.25 in two channels (the two
// pixels of this fragment in the texel); the two lines come from v_uv_a and v_uv_b.
const char* kFsMonoHalf = R"(
precision mediump float;
uniform sampler2D u_tex;
uniform sampler2D u_sel;
varying vec2 v_uv;
varying vec2 v_uv_a;
varying vec2 v_uv_b;
void main() {
  float g = dot(texture2D(u_tex, v_uv_a) + texture2D(u_tex, v_uv_b), texture2D(u_sel, v_uv));
  gl_FragColor = vec4(g, g, g, 1.0);
})";

// Grey texture from the offscreen pass, bilinear, times the vertex colour (brightness).
const char* kFsGrey = R"(
precision mediump float;
uniform sampler2D u_tex;
varying vec2 v_uv;
varying vec4 v_col;
void main() { gl_FragColor = vec4(texture2D(u_tex, v_uv).rgb * v_col.rgb, 1.0); })";

const char* kFsSolid = R"(
precision mediump float;
varying vec4 v_col;
void main() { gl_FragColor = v_col; })";

const char* kFsText = R"(
precision mediump float;
uniform sampler2D u_tex;
varying vec2 v_uv;
varying vec4 v_col;
void main() { gl_FragColor = vec4(v_col.rgb, v_col.a * texture2D(u_tex, v_uv).a); })";

GLuint shader(GLenum type, const char* src) {
  GLuint s = glCreateShader(type);
  glShaderSource(s, 1, &src, nullptr);
  glCompileShader(s);
  GLint ok = 0;
  glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char msg[512];
    glGetShaderInfoLog(s, sizeof(msg), nullptr, msg);
    log("gles: shader error: %s", msg);
  }
  return s;
}

void push_quad(std::vector<float>& v, float x0, float y0, float x1, float y1, float u0, float v0,
               float u1, float v1, Rgba c) {
  const float q[6][4] = {{x0, y0, u0, v0}, {x1, y0, u1, v0}, {x0, y1, u0, v1},
                         {x1, y0, u1, v0}, {x1, y1, u1, v1}, {x0, y1, u0, v1}};
  for (const auto& p : q) v.insert(v.end(), {p[0], p[1], p[2], p[3], c.r, c.g, c.b, c.a});
}

constexpr int kStride = 8 * sizeof(float);

constexpr EGLint kFourccABGR8888 = 0x34324241;  // DRM_FORMAT_ABGR8888 'AB24': bytes R, G, B, A

void draw_quad(const std::vector<float>& v) {
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, kStride, v.data());
  glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, kStride, v.data() + 2);
  glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, kStride, v.data() + 4);
  for (int i = 0; i < 3; i++) glEnableVertexAttribArray(GLuint(i));
  glDrawArrays(GL_TRIANGLES, 0, GLsizei(v.size() / 8));
}

void nearest_clamp() {
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

bool has_ext(const char* list, const char* name) {
  if (!list) return false;
  const size_t n = std::strlen(name);
  for (const char* p = std::strstr(list, name); p; p = std::strstr(p + 1, name)) {
    if ((p == list || p[-1] == ' ') && (p[n] == ' ' || p[n] == '\0')) return true;
  }
  return false;
}

}  // namespace

Renderer::~Renderer() {
  if (dpy_ != EGL_NO_DISPLAY) {
    forget_camera(0);
    forget_camera(1);
    eglMakeCurrent(dpy_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (ctx_ != EGL_NO_CONTEXT) eglDestroyContext(dpy_, ctx_);
    if (surf_ != EGL_NO_SURFACE) eglDestroySurface(dpy_, surf_);
    eglTerminate(dpy_);
  }
}

bool Renderer::init() {
  // Screen size from the framebuffer driver (xlnxdrmfb on the PS DisplayPort)
  const int fb = open("/dev/fb0", O_RDONLY);
  fb_var_screeninfo vi{};
  if (fb < 0 || ioctl(fb, FBIOGET_VSCREENINFO, &vi) < 0) {
    log("gles: cannot query /dev/fb0 (is a monitor connected to the mini DisplayPort?)");
    if (fb >= 0) close(fb);
    return false;
  }
  close(fb);
  width_  = int(vi.xres);
  height_ = int(vi.yres);
  g_win   = {static_cast<unsigned short>(width_), static_cast<unsigned short>(height_)};

  dpy_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  EGLint major = 0, minor = 0;
  if (dpy_ == EGL_NO_DISPLAY || !eglInitialize(dpy_, &major, &minor)) {
    log("gles: eglInitialize failed (fbdev libMali first in LD_LIBRARY_PATH? see p02-rx-run.sh)");
    return false;
  }
  const EGLint cfg_attr[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                             EGL_RED_SIZE, int(vi.red.length), EGL_GREEN_SIZE, int(vi.green.length),
                             EGL_BLUE_SIZE, int(vi.blue.length), EGL_NONE};
  EGLConfig cfg;
  EGLint    n = 0;
  if (!eglChooseConfig(dpy_, cfg_attr, &cfg, 1, &n) || n < 1) {
    log("gles: no EGL config for %d bpp", int(vi.bits_per_pixel));
    return false;
  }
  surf_ = eglCreateWindowSurface(dpy_, cfg, reinterpret_cast<EGLNativeWindowType>(&g_win), nullptr);
  const EGLint ctx_attr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
  ctx_ = eglCreateContext(dpy_, cfg, EGL_NO_CONTEXT, ctx_attr);
  if (surf_ == EGL_NO_SURFACE || ctx_ == EGL_NO_CONTEXT || !eglMakeCurrent(dpy_, surf_, surf_, ctx_)) {
    log("gles: surface / context creation failed (0x%x)", eglGetError());
    return false;
  }
  eglSwapInterval(dpy_, 1);
  log("gles: EGL %d.%d, %s, %s, %dx%d %d bpp", major, minor, glGetString(GL_RENDERER),
      glGetString(GL_VERSION), width_, height_, int(vi.bits_per_pixel));

  const char* egl_ext = eglQueryString(dpy_, EGL_EXTENSIONS);
  const char* gl_ext  = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
  create_image_  = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
  destroy_image_ = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
  image_target_  = reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(
      eglGetProcAddress("glEGLImageTargetTexture2DOES"));
  dmabuf_ok_ = has_ext(egl_ext, "EGL_EXT_image_dma_buf_import") && has_ext(gl_ext, "GL_OES_EGL_image") &&
               create_image_ && destroy_image_ && image_target_;
  if (!dmabuf_ok_) {
    log("gles: EGL_EXT_image_dma_buf_import / GL_OES_EGL_image missing: no zero-copy textures");
    return false;
  }

  prog_mono_      = program(kVsPixel, kFsMono);
  prog_mono_half_ = program(kVsPixel, kFsMonoHalf);
  prog_grey_      = program(kVsPixel, kFsGrey);
  prog_solid_     = program(kVsPixel, kFsSolid);
  prog_text_      = program(kVsPixel, kFsText);

  glGenTextures(1, &tex_font_);
  glBindTexture(GL_TEXTURE_2D, tex_font_);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, font::kAtlasW, font::kAtlasH, 0, GL_ALPHA,
               GL_UNSIGNED_BYTE, font::kAtlas);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);

  glViewport(0, 0, width_, height_);
  glEnable(GL_BLEND);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  return true;
}

GLuint Renderer::program(const char* vs, const char* fs) {
  GLuint p = glCreateProgram();
  glAttachShader(p, shader(GL_VERTEX_SHADER, vs));
  glAttachShader(p, shader(GL_FRAGMENT_SHADER, fs));
  glBindAttribLocation(p, 0, "a_pos");
  glBindAttribLocation(p, 1, "a_uv");
  glBindAttribLocation(p, 2, "a_col");
  glLinkProgram(p);
  GLint ok = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  if (!ok) log("gles: program link failed");
  return p;
}

// Selector textures for a line of w pixels (w is a multiple of 4):
//   full: w texels, texel x has 1.0 in channel x mod 4
//   half: w/2 texels, texel X has 0.25 in channels 0, 1 (X even) or 2, 3 (X odd)
void Renderer::make_selectors(int w) {
  if (tex_sel_ && sel_w_ == w) return;
  std::vector<uint8_t> full(size_t(w) * 4, 0), half(size_t(w / 2) * 4, 0);
  for (int x = 0; x < w; x++) full[size_t(x) * 4 + size_t(x & 3)] = 255;
  for (int x = 0; x < w / 2; x++) {
    const size_t c = (x & 1) ? 2 : 0;
    half[size_t(x) * 4 + c] = half[size_t(x) * 4 + c + 1] = 64;
  }
  if (!tex_sel_) {
    glGenTextures(1, &tex_sel_);
    glGenTextures(1, &tex_sel_half_);
  }
  glBindTexture(GL_TEXTURE_2D, tex_sel_);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, full.data());
  nearest_clamp();
  glBindTexture(GL_TEXTURE_2D, tex_sel_half_);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w / 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, half.data());
  nearest_clamp();
  sel_w_ = w;
}

bool Renderer::import_mono(int cam, int slot, int dmabuf_fd, int w, int h, int stride, int offset) {
  if (!dmabuf_ok_ || cam < 0 || cam > 1 || slot < 0) return false;
  if (w % 4 || h % 2 || stride != w) {
    log("gles: camera %d: %dx%d stride %d: the width must be a multiple of 4, the height of 2, no line padding", cam, w, h, stride);
    return false;
  }
  Cam& c = cam_[cam];
  if (c.w != w || c.h != h) forget_camera(cam);
  c.w = w;
  c.h = h;
  if (int(c.tex.size()) <= slot) {
    c.tex.resize(size_t(slot) + 1, 0);
    c.img.resize(size_t(slot) + 1, EGL_NO_IMAGE_KHR);
  }
  const EGLint attr[] = {EGL_WIDTH, w / 4, EGL_HEIGHT, h, EGL_LINUX_DRM_FOURCC_EXT, kFourccABGR8888,
                         EGL_DMA_BUF_PLANE0_FD_EXT, dmabuf_fd, EGL_DMA_BUF_PLANE0_OFFSET_EXT, offset,
                         EGL_DMA_BUF_PLANE0_PITCH_EXT, stride, EGL_NONE};
  EGLImageKHR img = create_image_(dpy_, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attr);
  if (img == EGL_NO_IMAGE_KHR) {
    log("gles: dma-buf import of camera %d buffer %d failed (0x%x)", cam, slot, eglGetError());
    return false;
  }
  GLuint tex = 0;
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  nearest_clamp();
  image_target_(GL_TEXTURE_2D, static_cast<GLeglImageOES>(img));
  if (glGetError() != GL_NO_ERROR) {
    log("gles: texture on camera %d buffer %d failed", cam, slot);
    glDeleteTextures(1, &tex);
    destroy_image_(dpy_, img);
    return false;
  }
  c.tex[size_t(slot)] = tex;
  c.img[size_t(slot)] = img;
  return true;
}

void Renderer::forget_camera(int cam) {
  Cam& c = cam_[cam];
  for (GLuint t : c.tex)
    if (t) glDeleteTextures(1, &t);
  for (EGLImageKHR i : c.img)
    if (i != EGL_NO_IMAGE_KHR && destroy_image_) destroy_image_(dpy_, i);
  for (Target* t : {&c.full, &c.half}) {
    if (t->fbo) glDeleteFramebuffers(1, &t->fbo);
    if (t->tex) glDeleteTextures(1, &t->tex);
    *t = Target{};
  }
  c.tex.clear();
  c.img.clear();
  c.w = c.h = 0;
}

bool Renderer::make_target(Target& t, int w, int h) {
  if (t.fbo && t.w == w && t.h == h) return true;
  if (!t.fbo) {
    glGenFramebuffers(1, &t.fbo);
    glGenTextures(1, &t.tex);
  }
  glBindTexture(GL_TEXTURE_2D, t.tex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.tex, 0);
  const bool ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  if (!ok) {
    log("gles: offscreen framebuffer %dx%d incomplete", w, h);
    return false;
  }
  t.w = w;
  t.h = h;
  return true;
}

void Renderer::begin() {
  glClearColor(0.04f, 0.05f, 0.07f, 1.f);
  glClear(GL_COLOR_BUFFER_BIT);
  solid_.clear();
  text_.clear();
}

void Renderer::camera(int cam, int slot, float x, float y, float w, float h, bool half, float brightness) {
  if (cam < 0 || cam > 1) return;
  Cam& c = cam_[cam];
  if (slot < 0 || slot >= int(c.tex.size()) || !c.tex[size_t(slot)]) return;
  make_selectors(c.w);
  Target&   t  = half ? c.half : c.full;
  const int tw = half ? c.w / 2 : c.w, th = half ? c.h / 2 : c.h;
  if (!make_target(t, tw, th)) return;

  // pass 1: grey picture at the source size (or half of it) into the offscreen texture. The rows
  // are flipped by the pixel-to-clip mapping; pass 2 undoes that.
  glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
  glViewport(0, 0, tw, th);
  glDisable(GL_BLEND);
  const GLuint prog = half ? prog_mono_half_ : prog_mono_;
  glUseProgram(prog);
  glUniform2f(glGetUniformLocation(prog, "u_screen"), float(tw), float(th));
  glUniform1f(glGetUniformLocation(prog, "u_dv"), 0.5f / float(c.h));
  glUniform1i(glGetUniformLocation(prog, "u_tex"), 0);
  glUniform1i(glGetUniformLocation(prog, "u_sel"), 1);
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, half ? tex_sel_half_ : tex_sel_);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, c.tex[size_t(slot)]);
  std::vector<float> v;
  push_quad(v, 0, 0, float(tw), float(th), 0.f, 0.f, 1.f, 1.f, {1, 1, 1, 1});
  draw_quad(v);

  // pass 2: bilinear scale to the screen
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, width_, height_);
  v.clear();
  push_quad(v, x, y, x + w, y + h, 0.f, 1.f, 1.f, 0.f, {brightness, brightness, brightness, 1});
  glUseProgram(prog_grey_);
  glUniform2f(glGetUniformLocation(prog_grey_, "u_screen"), float(width_), float(height_));
  glUniform1f(glGetUniformLocation(prog_grey_, "u_dv"), 0.f);
  glUniform1i(glGetUniformLocation(prog_grey_, "u_tex"), 0);
  glBindTexture(GL_TEXTURE_2D, t.tex);
  draw_quad(v);
  glEnable(GL_BLEND);
}

bool Renderer::dump_camera(int cam, int slot, bool half, const std::string& path) {
  if (cam < 0 || cam > 1) return false;
  Cam& c = cam_[cam];
  if (slot < 0 || slot >= int(c.tex.size()) || !c.tex[size_t(slot)]) return false;
  camera(cam, slot, 0, 0, 1, 1, half);  // pass 1 fills the offscreen texture (pass 2 draws one pixel)
  Target& t = half ? c.half : c.full;
  std::vector<uint8_t> rgba(size_t(t.w) * size_t(t.h) * 4);
  glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
  glReadPixels(0, 0, t.w, t.h, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return false;
  std::fprintf(f, "P5\n%d %d\n255\n", t.w, t.h);
  // Pass 1 maps picture line 0 to the top of clip space, which is the last row for glReadPixels:
  // write the rows from the last to the first to get the picture upright.
  std::vector<uint8_t> row(static_cast<size_t>(t.w));
  for (int y = t.h - 1; y >= 0; y--) {
    const uint8_t* s = rgba.data() + size_t(y) * size_t(t.w) * 4;
    for (int x = 0; x < t.w; x++) row[size_t(x)] = s[4 * x];
    std::fwrite(row.data(), 1, row.size(), f);
  }
  return std::fclose(f) == 0;
}

void Renderer::rect(float x, float y, float w, float h, Rgba c) {
  push_quad(solid_, x, y, x + w, y + h, 0, 0, 0, 0, c);
}

void Renderer::frame_rect(float x, float y, float w, float h, float t, Rgba c) {
  rect(x, y, w, t, c);
  rect(x, y + h - t, w, t, c);
  rect(x, y + t, t, h - 2 * t, c);
  rect(x + w - t, y + t, t, h - 2 * t, c);
}

float Renderer::text_width(const std::string& s, float scale) const {
  return float(s.size()) * font::kCellW * scale * 0.9f;
}

float Renderer::line_height(float scale) const { return font::kCellH * scale; }

void Renderer::text(float x, float y, const std::string& s, float scale, Rgba c) {
  const float cw = font::kCellW * scale, ch = font::kCellH * scale, adv = cw * 0.9f;
  x = std::floor(x + 0.5f);  // whole pixels: the glyphs stay sharp
  y = std::floor(y + 0.5f);
  for (char chr : s) {
    const int code = static_cast<unsigned char>(chr);
    if (code > font::kFirst && code <= font::kLast) {
      const int   i  = code - font::kFirst;
      // half-texel inset: linear filtering never samples the neighbouring cell
      const float u0 = (float((i % font::kCols) * font::kCellW) + 0.5f) / font::kAtlasW;
      const float v0 = (float((i / font::kCols) * font::kCellH) + 0.5f) / font::kAtlasH;
      const float u1 = u0 + float(font::kCellW - 1) / font::kAtlasW;
      const float v1 = v0 + float(font::kCellH - 1) / font::kAtlasH;
      push_quad(text_, x, y, x + cw, y + ch, u0, v0, u1, v1, c);
    }
    x += adv;
  }
}

void Renderer::text_shadow(float x, float y, const std::string& s, float scale, Rgba c) {
  const float d = std::max(1.f, 2.f * scale);
  const Rgba  k{0.f, 0.f, 0.f, 0.75f * c.a};
  text(x - d, y - d, s, scale, k);
  text(x + d, y - d, s, scale, k);
  text(x - d, y + d, s, scale, k);
  text(x + d, y + d, s, scale, k);
  text(x, y, s, scale, c);
}

void Renderer::flush_solid() {
  if (solid_.empty()) return;
  glUseProgram(prog_solid_);
  glUniform2f(glGetUniformLocation(prog_solid_, "u_screen"), float(width_), float(height_));
  glUniform1f(glGetUniformLocation(prog_solid_, "u_dv"), 0.f);
  draw_quad(solid_);
}

void Renderer::flush_text() {
  if (text_.empty()) return;
  glUseProgram(prog_text_);
  glUniform2f(glGetUniformLocation(prog_text_, "u_screen"), float(width_), float(height_));
  glUniform1f(glGetUniformLocation(prog_text_, "u_dv"), 0.f);
  glUniform1i(glGetUniformLocation(prog_text_, "u_tex"), 0);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, tex_font_);
  draw_quad(text_);
}

void Renderer::end(const std::string& shot_path, int shot_step) {
  flush_solid();
  flush_text();
  if (!shot_path.empty() && !save_ppm(shot_path, std::max(1, shot_step))) log("gles: cannot write %s", shot_path.c_str());
  eglSwapBuffers(dpy_, surf_);
}

// Reads the composed back buffer (call before eglSwapBuffers).
bool Renderer::save_ppm(const std::string& path, int step) {
  std::vector<uint8_t> rgba(size_t(width_) * size_t(height_) * 4);
  glReadPixels(0, 0, width_, height_, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return false;
  const int ow = (width_ + step - 1) / step, oh = (height_ + step - 1) / step;
  std::fprintf(f, "P6\n%d %d\n255\n", ow, oh);
  std::vector<uint8_t> row(size_t(ow) * 3);
  for (int oy = 0; oy < oh; oy++) {
    // glReadPixels starts at the bottom line: the top line of the screen is the last row
    const uint8_t* s = rgba.data() + size_t(height_ - 1 - oy * step) * size_t(width_) * 4;
    for (int ox = 0; ox < ow; ox++) {
      const int x = ox * step;
      row[size_t(3 * ox)]     = s[4 * x];
      row[size_t(3 * ox + 1)] = s[4 * x + 1];
      row[size_t(3 * ox + 2)] = s[4 * x + 2];
    }
    std::fwrite(row.data(), 1, row.size(), f);
  }
  std::fclose(f);
  return true;
}

}  // namespace p02
