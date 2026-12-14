// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ANADOLOGIC
// p02-rx - Mali-400 OpenGL ES 2.0 composition on the DisplayPort framebuffer (EGL fbdev backend).
#pragma once

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

#include <cstdint>
#include <string>
#include <vector>

namespace p02 {

struct Rgba {
  float r, g, b, a;
};

class Renderer {
 public:
  ~Renderer();
  bool init();  // full-screen window on /dev/fb0
  int  width() const { return width_; }
  int  height() const { return height_; }

  // Zero copy: a texture on each receive buffer through EGL_EXT_image_dma_buf_import. The GPU reads
  // the buffer that the frame-write DMA filled; nothing is uploaded. The Mono8 bytes are imported
  // as ABGR8888, so one texel holds four pixels; the shader picks the right one.
  //   cam, slot   camera (0 / 1) and buffer of its ring
  //   offset      where the picture starts in the buffer (behind the frame information block)
  bool import_mono(int cam, int slot, int dmabuf_fd, int w, int h, int stride, int offset);
  void forget_camera(int cam);  // destroy the textures of a camera (other picture size)

  void begin();
  // Draws buffer slot of camera cam into the rectangle. half = true: through an offscreen texture
  // of half the picture size (2 x 2 pixels averaged): faster, for views up to about half the size.
  void camera(int cam, int slot, float x, float y, float w, float h, bool half, float brightness = 1.f);
  void rect(float x, float y, float w, float h, Rgba c);
  void frame_rect(float x, float y, float w, float h, float t, Rgba c);
  void text(float x, float y, const std::string& s, float scale, Rgba c);
  // Text with a thin dark outline: readable on any video, no background box.
  void text_shadow(float x, float y, const std::string& s, float scale, Rgba c);
  float text_width(const std::string& s, float scale) const;
  float line_height(float scale) const;
  // Draws the batched geometry and swaps buffers; optionally saves the composed frame as PPM
  // (every shot_step-th pixel and line).
  void end(const std::string& shot_path = "", int shot_step = 1);
  // Test: draws buffer slot of camera cam into its offscreen texture (full or half size) and saves
  // that texture as a PGM file: what the GPU made of the buffer, before any scaling.
  bool dump_camera(int cam, int slot, bool half, const std::string& path);

 private:
  struct Target {  // offscreen texture
    GLuint fbo = 0, tex = 0;
    int    w = 0, h = 0;
  };
  struct Cam {
    int w = 0, h = 0;
    std::vector<GLuint>      tex;
    std::vector<EGLImageKHR> img;
    Target full, half;
  };

  bool   save_ppm(const std::string& path, int step);
  bool   make_target(Target& t, int w, int h);
  void   make_selectors(int w);
  GLuint program(const char* vs, const char* fs);
  void   flush_solid();
  void   flush_text();

  EGLDisplay dpy_ = EGL_NO_DISPLAY;
  EGLSurface surf_ = EGL_NO_SURFACE;
  EGLContext ctx_ = EGL_NO_CONTEXT;
  int        width_ = 0, height_ = 0;
  GLuint     prog_mono_ = 0, prog_mono_half_ = 0, prog_grey_ = 0, prog_solid_ = 0, prog_text_ = 0;
  GLuint     tex_font_ = 0, tex_sel_ = 0, tex_sel_half_ = 0;
  int        sel_w_ = 0;
  bool       dmabuf_ok_ = false;
  Cam        cam_[2];
  PFNEGLCREATEIMAGEKHRPROC            create_image_ = nullptr;
  PFNEGLDESTROYIMAGEKHRPROC           destroy_image_ = nullptr;
  PFNGLEGLIMAGETARGETTEXTURE2DOESPROC image_target_ = nullptr;
  std::vector<float> solid_, text_;  // batched vertices
};

}  // namespace p02
