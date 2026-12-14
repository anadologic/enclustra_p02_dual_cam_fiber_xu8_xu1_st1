// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ANADOLOGIC
// p02-rx - Node B: the two camera streams from the fibre on the DisplayPort monitor.
//
//   Aurora -> depacketiser -> dma_rx0 / dma_rx1 (ring of buffers, written by the PL without
//   software) -> this program: newest complete frame of each stream -> Mali GLES2 -> mini DP
//
// The receive buffers are CMA dma-bufs. Each one is given to the GPU once as a texture
// (EGL_EXT_image_dma_buf_import), so a frame goes from the fibre to the screen without a copy by
// the CPU: the program only reads the 64-byte frame information block and the 16-byte trailer.
// Only frames with trailer status COMPLETE are shown (hardware 0.2, VIVADO_2024.1/PACKET_LAYER.md).
//
//   p02-rx [--layout sbs|pip|single] [--main 0|1] [--pip x,y,w] [--quality auto|full|half]
//          [--buffers N] [--ctl path] [--stats seconds] [--frames N] [--shot file.ppm]
//
//   --layout   sbs = side by side (default), pip = picture in picture, single = one camera
//   --main     camera that is the large picture (pip, single) or the left one (sbs); default 0
//   --pip      inset: left edge, top edge and width as parts of the screen (default 0.70,0.05,0.27)
//   --quality  full = every view through a texture of the camera size, half = of half the size
//              (2 x 2 pixels averaged, faster), auto = half for views up to about half the size
//   --buffers  buffers in each receive ring (default 6)
//   --ctl      control FIFO (default /tmp/p02.ctl), one command per line:
//                layout sbs|pip|single     main 0|1     swap     pip <x> <y> <w>
//                quality auto|full|half    stats on|off shot <file.ppm> [N] quit
//                                          (N: keep every N-th pixel and line of the screen)
//                dump <prefix>   test: what the GPU made of the newest buffer of each camera,
//                                before scaling: <prefix><cam>-full.pgm and <prefix><cam>-half.pgm
//                latency [N]     test: time from the screen, through a camera that looks at the
//                                monitor, back to the screen (N flips, default 40; see below)
//              e.g.  echo "layout pip" > /tmp/p02.ctl
//   --stats    seconds between two status lines on stdout (default 2)
//   --frames   stop after N screen frames (test); --shot: save screen frame 60 as a PPM file
//
// Link losses: a thread looks at the link once a millisecond (LinkWatch). For every loss the log
// gets the time the link was down and, for each stream, the time without a picture and the time
// from "link up" to the first picture:
//   p02-rx: link DOWN (loss 1, status 0x144)
//   p02-rx: link UP after 4012 ms
//   p02-rx: stream 0: picture back 21 ms after link up, 4051 ms without a picture, 121 frames missing
// Link times are exact to about 1 ms; picture times are taken in the main loop, which can be
// up to one screen refresh (17 ms) late.
//
// Latency test ("latency" in the control FIFO, with a camera that looks at the monitor; focus is
// not needed): the whole screen changes between black and white at random times. For every
// change the program measures the time from the buffer swap that showed the new colour to the
// buffer swap that would show the first camera frame with the new brightness. The delay of the
// monitor is in both ends of this time, so it is the time from light out of the monitor to light
// out of the monitor: camera, Ethernet, Node A, fibre, Node B and display together. The flip
// comes at a random moment of the camera frame period, so the values spread over one frame
// period (33 ms at 30 fps): minimum, mean and maximum go to the log.
//
// Start it with p02-rx-run.sh (fbdev libMali, framebuffer console off). Runs as root.

#include <fcntl.h>
#include <sys/stat.h>

#include <algorithm>
#include <cmath>
#include <csignal>
#include <string>
#include <vector>

#include "p02_hw.hpp"
#include "renderer.hpp"

using namespace p02;

namespace {

volatile std::sig_atomic_t g_stop = 0;
void on_signal(int) { g_stop = 1; }

enum class Layout { Sbs, Pip, Single };
enum class Quality { Auto, Full, Half };

struct Options {
  Layout      layout   = Layout::Sbs;
  int         main_cam = 0;
  float       pip_x = 0.70f, pip_y = 0.05f, pip_w = 0.27f;
  Quality     quality  = Quality::Auto;
  unsigned    buffers  = 6;
  std::string ctl      = "/tmp/p02.ctl";
  double      stats_s  = 2;
  uint64_t    frames   = 0;
  std::string shot;
  bool        overlay  = true;
};

struct Stream {
  RxRing         ring;
  int            latest   = -1;   // buffer with the newest complete camera frame, -1 = none
  double         t_latest = 0;    // when it arrived (ms)
  p02_frame_info info{};          // of that frame
  int            imp_w = 0, imp_h = 0, imp_off = 0;  // picture layout the textures were made for
  bool           imp_failed = false;
  uint64_t       good = 0, aborted = 0, broken = 0, other = 0, missing = 0;
  int64_t        last_number = -1;
  uint64_t       good_stat = 0;   // good at the last status line
  uint64_t       good_hud  = 0;   // good at the last update of the text on the screen
  double         fps = 0;
  bool           measure  = false;  // latency test: take the mean grey value of every frame
  bool           mean_new = false;
  double         mean     = -1;
};

// One link loss, from the last picture before it to the first picture after it.
struct Outage {
  bool     open      = false;
  unsigned number    = 0;        // losses so far
  double   t_down    = 0;        // link down (ms)
  double   t_up      = 0;        // link up again; 0 while it is down
  double   t_last[2] = {0, 0};   // last good frame of each stream before the loss
  uint64_t missing0[2] = {0, 0};
  bool     back[2]   = {true, true};
  double   worst_ms  = -1;       // longest time without a picture in this loss so far
  double   last_ms   = -1;       // the same of the last finished loss (for the screen); -1 = none
};

bool camera_frame(const uint8_t* p, uint32_t bytes, int stream, p02_frame_info* info) {
  if (bytes < P02_INFO_BYTES + 8) return false;
  std::memcpy(info, p, sizeof *info);
  return info->magic == P02_INFO_MAGIC && info->version == P02_INFO_VERSION && info->info_bytes >= P02_INFO_BYTES
         && info->pixel_format == P02_PIXFMT_MONO8 && info->camera == uint32_t(stream)
         && info->payload_bytes == bytes - info->info_bytes && info->stride >= info->width
         && uint64_t(info->stride) * info->height == info->payload_bytes;
}

// Latency test: the screen flips between black and white; see the head of this file.
struct Latency {
  static constexpr int kLearn = 4;  // first flips: only learn how large the step of a stream is
  bool     active  = false;
  int      flips   = 0;      // flips shown so far
  int      total   = 0;      // flips to show
  bool     white   = false;
  bool     pending = false;  // colour changed, the frame with it is not swapped yet
  double   t_flip  = 0;      // the swap of the first frame with the new colour returned (ms)
  double   t_next  = 0;      // time of the next flip
  uint32_t rnd     = 2463534242u;
  struct S {
    double before  = -1;     // mean grey value of the last frame before the flip
    double last    = -1;     // mean grey value of the newest frame
    double peak    = 0;      // largest change in the right direction after this flip
    double step    = 0;      // learned: usual size of that change
    bool   waiting = false;  // the answer to this flip was not seen yet
    bool   seen    = false;  // answer seen in this turn of the loop: its time ends at the next swap
    double t_seen  = 0;
    std::vector<double> total_ms;    // swap of the flip -> swap after the answer was seen
    std::vector<double> display_ms;  // of it: answer seen -> swap
  } s[2];
};

// Mean grey value of a Mono8 picture from every 8th pixel of every 8th line.
double sample_mean(const uint8_t* px, const p02_frame_info& i) {
  uint64_t sum = 0, n = 0;
  for (uint32_t y = 4; y < i.height; y += 8) {
    const uint8_t* row = px + uint64_t(y) * i.stride;
    for (uint32_t x = 4; x < i.width; x += 8) {
      sum += row[x];
      ++n;
    }
  }
  return n ? double(sum) / double(n) : 0.0;
}

// Takes every completed buffer of the ring; remembers the newest complete camera frame.
bool service(Stream& st, int s) {
  bool    fresh = false;
  RxFrame f;
  while (st.ring.poll(f)) {
    const p02_frame_trailer* t = f.trailer;
    p02_frame_info info;
    if (!t || t->magic != P02_TRAILER_MAGIC || t->stream != s) {
      ++st.broken;
    } else if (t->status != P02_ST_COMPLETE) {
      ++st.aborted;
    } else if (!camera_frame(f.data, t->frame_bytes, s, &info)) {
      ++st.other;  // a complete frame that is not a Mono8 picture (test frame of p02-link)
    } else {
      ++st.good;
      if (st.last_number >= 0 && int64_t(info.frame_number) > st.last_number + 1) {
        st.missing += uint64_t(int64_t(info.frame_number) - st.last_number - 1);
      }
      st.last_number = info.frame_number;
      st.latest      = int(f.index);
      st.t_latest    = now_ms();
      st.info        = info;
      fresh          = true;
      if (st.measure) {
        st.mean     = sample_mean(f.data + info.info_bytes, info);
        st.mean_new = true;
      }
      st.ring.release();
      continue;
    }
    // The DMA has written something else into this buffer: the frame it held is gone
    if (int(f.index) == st.latest) st.latest = -1;
    st.ring.release();
  }
  return fresh;
}

// Textures on the buffers of the ring, made again when the picture layout changes.
void import_if_needed(Renderer& gl, Stream& st, int s) {
  if (st.latest < 0) return;
  const int w = st.info.width, h = st.info.height, off = st.info.info_bytes;
  if (w == st.imp_w && h == st.imp_h && off == st.imp_off) return;
  gl.forget_camera(s);
  st.imp_failed = false;
  for (unsigned i = 0; i < st.ring.n; ++i) {
    if (!gl.import_mono(s, int(i), st.ring.buf[i].fd, w, h, int(st.info.stride), off)) {
      st.imp_failed = true;
      break;
    }
  }
  st.imp_w   = w;
  st.imp_h   = h;
  st.imp_off = off;
  std::printf("p02-rx: stream %d: Mono8 %dx%d, %u buffers as textures: %s\n", s, w, h, st.ring.n,
              st.imp_failed ? "FAILED" : "ok");
  std::fflush(stdout);
}

struct View {
  float x, y, w, h;
};

// Largest rectangle with the aspect ratio of the picture inside the box, centred.
View fit(float bx, float by, float bw, float bh, float aspect) {
  float w = bw, h = bw / aspect;
  if (h > bh) {
    h = bh;
    w = bh * aspect;
  }
  return {bx + (bw - w) / 2, by + (bh - h) / 2, w, h};
}

// Text on the screen: dark panels that let the picture through, labels in grey, values in white
// (amber when a counter is not 0), the green of the ANADOLOGIC logo for "good" and as accent.
const Rgba kPanel{0.02f, 0.035f, 0.03f, 0.74f};
const Rgba kAccent{0.f, 0.816f, 0.408f, 1};  // #00D068
const Rgba kWhite{0.96f, 0.97f, 0.96f, 1};
const Rgba kDim{0.56f, 0.63f, 0.60f, 1};
const Rgba kWarn{1.f, 0.74f, 0.20f, 1};
const Rgba kBad{1.f, 0.33f, 0.27f, 1};

// Values of the status bar, taken once a second (the link state at every draw).
struct Hud {
  bool     link_up = false;
  char     node    = '?';
  uint32_t hw      = 0;
  double   disp_fps = 0;
  uint64_t missing[2] = {0, 0}, aborted[2] = {0, 0};
  uint32_t crc = 0, fmt = 0, down = 0;
  double   last_loss_ms = -1;  // -1 = no link loss so far
};

// Status dot: two crossed rectangles, close enough to a circle at this size.
void draw_dot(Renderer& gl, float x, float y, float d, Rgba c) {
  const float k = std::floor(d * 0.25f);
  gl.rect(x + k, y, d - 2 * k, d, c);
  gl.rect(x, y + k, k, d - 2 * k, c);
  gl.rect(x + d - k, y + k, k, d - 2 * k, c);
}

void draw_view(Renderer& gl, const Options& o, Stream& st, int s, const View& v, bool border) {
  const double age   = now_ms() - st.t_latest;
  const bool   have  = st.latest >= 0 && !st.imp_failed;
  const bool   stale = !have || age > 500;
  if (have) {
    const bool half = o.quality == Quality::Half
                      || (o.quality == Quality::Auto && v.w <= 0.65f * float(st.imp_w));
    gl.camera(s, st.latest, v.x, v.y, v.w, v.h, half, stale ? 0.35f : 1.f);
  } else {
    gl.rect(v.x, v.y, v.w, v.h, {0.08f, 0.09f, 0.11f, 1});
  }
  if (border) gl.frame_rect(v.x - 2, v.y - 2, v.w + 4, v.h + 4, 2, kAccent);
  if (stale) {
    const float       sc  = std::max(0.5f, std::min(0.9f, v.w / 1100.f));
    const std::string msg = "NO SIGNAL";
    const float tw = gl.text_width(msg, sc), lh = gl.line_height(sc), px = 22 * sc, py = 8 * sc;
    const float x = v.x + (v.w - tw) / 2, y = v.y + (v.h - lh) / 2;
    gl.rect(x - px, y - py, tw + 2 * px, lh + 2 * py, kPanel);
    gl.rect(x - px, y + lh + py - 2, tw + 2 * px, 2, kBad);
    gl.text(x, y, msg, sc, kBad);
  }
  if (o.overlay) {
    // Tag in the corner: accent bar, state dot, camera, frame rate
    const float sc = std::max(0.45f, std::min(0.6f, v.w / 1700.f));
    const float lh = gl.line_height(sc), u = sc / 0.5f, pad = 10 * u, gap = 14 * u, dot = std::round(10 * u);
    char name[16], fps[24] = "";
    std::snprintf(name, sizeof name, "CAM %d", s + 1);
    if (have) std::snprintf(fps, sizeof fps, "%.1f fps", st.fps);
    const float m = 12 * u, h = lh + 8 * u;
    float w = 4 + pad + dot + 8 * u + gl.text_width(name, sc) + pad;
    if (have) w += gap + gl.text_width(fps, sc);
    float x = v.x + m;
    const float y = v.y + m, ty = y + 4 * u;
    gl.rect(x, y, w, h, kPanel);
    gl.rect(x, y, 4, h, kAccent);
    x += 4 + pad;
    draw_dot(gl, x, y + (h - dot) / 2, dot, stale ? kBad : kAccent);
    x += dot + 8 * u;
    gl.text(x, ty, name, sc, kWhite);
    x += gl.text_width(name, sc);
    if (have) gl.text(x + gap, ty, fps, sc, kWhite);
  }
}

// Status bar along the bottom edge: label in grey, value behind it, a thin line between the fields.
void draw_bar(Renderer& gl, const Hud& hud, float W, float H) {
  const float sc = 0.5f, lh = gl.line_height(sc), bh = lh + 18, y = H - bh, ty = y + 10;
  gl.rect(0, y, W, bh, kPanel);
  gl.rect(0, y, W, 2, hud.link_up ? kAccent : kBad);
  float x = 18;
  bool  first = true;
  auto field = [&](const char* label, const std::string& value, Rgba c, bool dot = false) {
    if (!first) {
      gl.rect(x + 13, y + 10, 1, bh - 18, {kDim.r, kDim.g, kDim.b, 0.35f});
      x += 27;
    }
    first = false;
    gl.text(x, ty, label, sc, kDim);
    x += gl.text_width(label, sc) + 9;
    if (dot) {
      draw_dot(gl, x, y + 2 + (bh - 2 - 10) / 2, 10, c);
      x += 16;
    }
    gl.text(x, ty, value, sc, c);
    x += gl.text_width(value, sc);
  };
  auto count = [](uint64_t n) { return n ? kWarn : kWhite; };
  char buf[64];
  field("LINK", hud.link_up ? "UP" : "DOWN", hud.link_up ? kAccent : kBad, true);
  std::snprintf(buf, sizeof buf, "%.1f fps", hud.disp_fps);
  field("DISPLAY", buf, kWhite);
  std::snprintf(buf, sizeof buf, "%" PRIu64 " / %" PRIu64, hud.missing[0], hud.missing[1]);
  field("LOST FRAMES", buf, count(hud.missing[0] + hud.missing[1]));
  std::snprintf(buf, sizeof buf, "%" PRIu64 " / %" PRIu64, hud.aborted[0], hud.aborted[1]);
  field("FRAME ERRORS", buf, count(hud.aborted[0] + hud.aborted[1]));
  std::snprintf(buf, sizeof buf, "%u", hud.crc);
  field("CRC ERRORS", buf, count(hud.crc));
  std::snprintf(buf, sizeof buf, "%u", hud.fmt);
  field("FORMAT ERRORS", buf, count(hud.fmt));
  std::snprintf(buf, sizeof buf, "%u", hud.down);
  field("LINK LOSSES", buf, count(hud.down));
  if (hud.last_loss_ms >= 0) {
    std::snprintf(buf, sizeof buf, "%.2f s", hud.last_loss_ms / 1000.0);
    field("LAST LOSS", buf, kWhite);
  }
  std::snprintf(buf, sizeof buf, "NODE %c   HW %u.%u.%u", hud.node, hud.hw >> 16, (hud.hw >> 8) & 0xff, hud.hw & 0xff);
  const float rw = gl.text_width(buf, sc);
  if (x + 40 + rw + 18 <= W) gl.text(W - 18 - rw, ty, buf, sc, kDim);
}

void draw(Renderer& gl, const Options& o, Stream st[2], const Hud& hud, const std::string& shot, int shot_step) {
  const float W = float(gl.width()), H = float(gl.height());
  const int   a = o.main_cam, b = 1 - o.main_cam;
  auto aspect = [&](int s) { return st[s].imp_w ? float(st[s].imp_w) / float(st[s].imp_h) : 1624.f / 1240.f; };
  gl.begin();
  if (o.layout == Layout::Sbs) {
    draw_view(gl, o, st[a], a, fit(4, 0, W / 2 - 8, H, aspect(a)), false);
    draw_view(gl, o, st[b], b, fit(W / 2 + 4, 0, W / 2 - 8, H, aspect(b)), false);
  } else {
    draw_view(gl, o, st[a], a, fit(0, 0, W, H, aspect(a)), false);
    if (o.layout == Layout::Pip) {
      float w = std::max(0.05f, std::min(1.f, o.pip_w)) * W, h = w / aspect(b);
      if (h > H) {
        h = H;
        w = H * aspect(b);
      }
      const float x = std::max(0.f, std::min(W - w, o.pip_x * W)), y = std::max(0.f, std::min(H - h, o.pip_y * H));
      draw_view(gl, o, st[b], b, {x, y, w, h}, true);
    }
  }
  if (o.overlay) draw_bar(gl, hud, W, H);
  gl.end(shot, shot_step);
}

// One command line of the control FIFO. Returns false for "quit".
bool command(const std::string& line, Options& o, std::string& shot, std::string* dump = nullptr,
             int* shot_step = nullptr, int* latency = nullptr) {
  char  a[64] = "", b[192] = "";
  float x = 0, y = 0, w = 0;
  const int n = std::sscanf(line.c_str(), "%63s %191s", a, b);
  if (n < 1) return true;
  const std::string c = a, v = b;
  if (c == "quit") return false;
  if (c == "layout") {
    if (v == "sbs") o.layout = Layout::Sbs;
    else if (v == "pip") o.layout = Layout::Pip;
    else if (v == "single") o.layout = Layout::Single;
  } else if (c == "main" && (v == "0" || v == "1")) {
    o.main_cam = v[0] - '0';
  } else if (c == "swap") {
    o.main_cam = 1 - o.main_cam;
  } else if (c == "pip" && std::sscanf(line.c_str(), "%*s %f %f %f", &x, &y, &w) == 3) {
    o.pip_x = x;
    o.pip_y = y;
    o.pip_w = w;
  } else if (c == "quality") {
    o.quality = v == "full" ? Quality::Full : v == "half" ? Quality::Half : Quality::Auto;
  } else if (c == "stats") {
    o.overlay = v != "off";
  } else if (c == "shot" && n == 2) {
    int step = 1;
    std::sscanf(line.c_str(), "%*s %*s %d", &step);
    if (shot_step) *shot_step = step < 1 ? 1 : step;
    shot = v;
  } else if (c == "dump" && n == 2 && dump) {
    *dump = v;
  } else if (c == "latency" && latency) {
    const int flips = n == 2 ? std::atoi(b) : 40;
    *latency = std::max(4, std::min(1000, flips));
  } else {
    std::fprintf(stderr, "p02-rx: unknown command: %s\n", line.c_str());
  }
  return true;
}

void usage() {
  std::puts("usage: p02-rx [--layout sbs|pip|single] [--main 0|1] [--pip x,y,w] [--quality auto|full|half]\n"
            "              [--buffers N] [--ctl path] [--stats seconds] [--frames N] [--shot file.ppm]");
}

}  // namespace

int main(int argc, char** argv) {
  Options o;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto val = [&]() -> std::string {
      if (i + 1 >= argc) die("%s needs a value", a.c_str());
      return argv[++i];
    };
    std::string dummy;
    if (a == "--layout") { if (!command("layout " + val(), o, dummy)) return 1; }
    else if (a == "--main") command("main " + val(), o, dummy);
    else if (a == "--quality") command("quality " + val(), o, dummy);
    else if (a == "--pip") {
      if (std::sscanf(val().c_str(), "%f,%f,%f", &o.pip_x, &o.pip_y, &o.pip_w) != 3) die("--pip x,y,w");
    }
    else if (a == "--buffers") o.buffers = unsigned(std::strtoul(val().c_str(), nullptr, 0));
    else if (a == "--ctl") o.ctl = val();
    else if (a == "--stats") o.stats_s = std::strtod(val().c_str(), nullptr);
    else if (a == "--frames") o.frames = std::strtoull(val().c_str(), nullptr, 0);
    else if (a == "--shot") o.shot = val();
    else if (a == "-h" || a == "--help") { usage(); return 0; }
    else { usage(); die("unknown option %s", a.c_str()); }
  }
  if (o.buffers < 3 || o.buffers > 16) die("--buffers: 3 .. 16");
  if (o.stats_s <= 0) die("--stats must be greater than 0");

  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);

  Pl pl;
  pl.open();
  std::printf("p02-rx: node %c, hardware %u.%u.%u, link %s\n", pl.node(), pl.hw_version() >> 16,
              (pl.hw_version() >> 8) & 0xff, pl.hw_version() & 0xff, pl.link_up() ? "UP" : "DOWN");
  LinkWatch watch;
  watch.start(pl);
  Outage out;

  Renderer gl;
  if (!gl.init()) die("no display");

  // Receive rings: buffers for the largest frame the DMA can get (a camera frame is about 2 MB)
  Stream st[2];
  for (int s = 0; s < 2; ++s) {
    st[s].ring.r = pl.rx[s];
    st[s].ring.stop();
    st[s].ring.alloc(o.buffers, 4u << 20);
  }
  pl.packet_layer_reset();
  for (int s = 0; s < 2; ++s) st[s].ring.start();

  // Control FIFO, opened read + write so it never reports end of file
  mkfifo(o.ctl.c_str(), 0666);
  chmod(o.ctl.c_str(), 0666);
  const int   ctl = ::open(o.ctl.c_str(), O_RDWR | O_NONBLOCK);
  std::string ctl_buf;
  if (ctl < 0) std::fprintf(stderr, "p02-rx: cannot open the control FIFO %s\n", o.ctl.c_str());

  uint64_t    drawn = 0, drawn_stat = 0, drawn_hud = 0;
  double      t_stat = now_ms(), t_hud = t_stat, t_draw = 0, render_ms_sum = 0;
  std::string shot_now, dump_now;
  int         shot_step = 1, latency_cmd = 0;
  bool        dirty  = true;
  Hud         hud;
  hud.node = pl.node();
  hud.hw   = pl.hw_version();
  Latency     lat;

  while (!g_stop) {
    // Link changes first (their times come from the watch thread), then the frames
    LinkWatch::Event ev;
    while (watch.pop(ev)) {
      if (!ev.up) {
        if (!out.open) {
          out.open     = true;
          out.t_down   = ev.t_ms;
          out.worst_ms = -1;
          ++out.number;
          for (int s = 0; s < 2; ++s) {
            const bool had  = st[s].latest >= 0 && ev.t_ms - st[s].t_latest < 500;
            out.t_last[s]   = st[s].t_latest;
            out.missing0[s] = st[s].missing;
            out.back[s]     = !had;  // a stream without a picture before the loss is not waited for
          }
          std::printf("p02-rx: link DOWN (loss %u, status 0x%03x)\n", out.number, ev.status);
        } else {
          std::printf("p02-rx: link DOWN again, %.0f ms after the start of loss %u\n", ev.t_ms - out.t_down, out.number);
        }
        out.t_up = 0;
      } else if (out.open) {
        out.t_up = ev.t_ms;
        std::printf("p02-rx: link UP after %.0f ms\n", ev.t_ms - out.t_down);
      } else {
        std::printf("p02-rx: link UP\n");
      }
      std::fflush(stdout);
      dirty = true;
    }

    bool fresh = false;
    for (int s = 0; s < 2; ++s) {
      if (service(st[s], s)) {
        fresh = true;
        if (out.open && !out.back[s]) {
          if (out.t_up > 0) {
            const double no_picture = st[s].t_latest - out.t_last[s];
            out.back[s]  = true;
            out.worst_ms = std::max(out.worst_ms, no_picture);
            std::printf("p02-rx: stream %d: picture back %.0f ms after link up, %.0f ms without a picture, %" PRIu64
                        " frames missing\n", s, st[s].t_latest - out.t_up, no_picture, st[s].missing - out.missing0[s]);
            std::fflush(stdout);
          } else {
            out.t_last[s] = out.t_down;  // completed just before the loss, seen just after it
          }
        }
      }
      import_if_needed(gl, st[s], s);
    }
    if (out.open && out.t_up > 0) {
      if (out.back[0] && out.back[1]) {
        out.open = false;
        if (out.worst_ms >= 0) out.last_ms = out.worst_ms;
      } else if (now_ms() - out.t_up > 10000) {
        for (int s = 0; s < 2; ++s) {
          if (!out.back[s]) std::printf("p02-rx: stream %d: no picture 10 s after link up (sender?)\n", s);
        }
        std::fflush(stdout);
        out.open = false;
      }
    }

    if (ctl >= 0) {
      char    buf[256];
      ssize_t n;
      while ((n = ::read(ctl, buf, sizeof buf)) > 0) ctl_buf.append(buf, size_t(n));
      size_t nl;
      while ((nl = ctl_buf.find('\n')) != std::string::npos) {
        if (!command(ctl_buf.substr(0, nl), o, shot_now, &dump_now, &shot_step, &latency_cmd)) g_stop = 1;
        ctl_buf.erase(0, nl + 1);
        dirty = true;
      }
    }

    const double now = now_ms();
    // Text on the screen: new values once a second
    if (now - t_hud >= 1000.0) {
      const double dt = (now - t_hud) / 1000.0;
      hud.disp_fps = double(drawn - drawn_hud) / dt;
      for (int s = 0; s < 2; ++s) {
        st[s].fps       = double(st[s].good - st[s].good_hud) / dt;
        st[s].good_hud  = st[s].good;
        hud.missing[s]  = st[s].missing;
        hud.aborted[s]  = st[s].aborted;
      }
      hud.crc          = pl.regs.rd(P02_REG_RX_CRC_ERR);
      hud.fmt          = pl.regs.rd(P02_REG_RX_FMT_ERR);
      hud.down         = pl.regs.rd(P02_REG_RX_LINK_DOWN);
      hud.last_loss_ms = out.last_ms;
      t_hud            = now;
      drawn_hud        = drawn;
      dirty            = true;
    }

    // Status line of the log
    if (now - t_stat >= o.stats_s * 1000.0) {
      const double dt = (now - t_stat) / 1000.0;
      const double disp_fps = double(drawn - drawn_stat) / dt;
      double       fps[2];
      for (int s = 0; s < 2; ++s) {
        fps[s]          = double(st[s].good - st[s].good_stat) / dt;
        st[s].good_stat = st[s].good;
      }
      const uint32_t crc = pl.regs.rd(P02_REG_RX_CRC_ERR), fmt = pl.regs.rd(P02_REG_RX_FMT_ERR),
                     ovf = pl.regs.rd(P02_REG_RX_OVF_DROP), down = pl.regs.rd(P02_REG_RX_LINK_DOWN);
      const double render_ms = drawn > drawn_stat ? render_ms_sum / double(drawn - drawn_stat) : 0;
      std::printf("p02-rx: display %.1f fps, draw %.1f ms | cam0 %.1f fps good %" PRIu64 " closed %" PRIu64
                  " broken %" PRIu64 " missing %" PRIu64 " | cam1 %.1f fps good %" PRIu64 " closed %" PRIu64
                  " broken %" PRIu64 " missing %" PRIu64 " | ring overruns %" PRIu64 " / %" PRIu64
                  " | link %s, removed CRC %u format %u full %u, link-down %u\n",
                  disp_fps, render_ms, fps[0], st[0].good, st[0].aborted, st[0].broken, st[0].missing, fps[1],
                  st[1].good, st[1].aborted, st[1].broken, st[1].missing, st[0].ring.overruns, st[1].ring.overruns,
                  pl.link_up() ? "UP" : "DOWN", crc, fmt, ovf, down);
      std::fflush(stdout);
      t_stat        = now;
      drawn_stat    = drawn;
      render_ms_sum = 0;
    }

    // Latency test: start, look at the brightness of the new frames, next flip, end
    if (latency_cmd > 0 && !lat.active) {
      lat        = Latency{};
      lat.active = true;
      lat.total  = latency_cmd + Latency::kLearn;
      lat.t_next = now + 500;
      for (int s = 0; s < 2; ++s) st[s].measure = true;
      std::printf("p02-rx: latency test: %d flips of the screen (and %d before them to learn the brightness step)\n",
                  latency_cmd, Latency::kLearn);
      std::fflush(stdout);
    }
    latency_cmd = 0;
    if (lat.active) {
      for (int s = 0; s < 2; ++s) {
        Latency::S& ls = lat.s[s];
        if (!st[s].mean_new) continue;
        st[s].mean_new = false;
        ls.last        = st[s].mean;
        if (lat.flips == 0 || lat.pending || ls.before < 0) continue;
        const double d = lat.white ? ls.last - ls.before : ls.before - ls.last;  // change in the expected direction
        if (st[s].t_latest - lat.t_flip < 400) ls.peak = std::max(ls.peak, d);
        if (ls.waiting && d > std::max(3.0, 0.4 * ls.step)) {
          ls.waiting = false;
          ls.seen    = true;
          ls.t_seen  = st[s].t_latest;
        }
      }
      if (!lat.pending && now >= lat.t_next) {
        for (int s = 0; s < 2; ++s) {
          Latency::S& ls = lat.s[s];
          if (lat.flips > 0 && ls.peak > 0) ls.step = ls.step > 0 ? 0.7 * ls.step + 0.3 * ls.peak : ls.peak;
          ls.before = ls.last;
          ls.peak   = 0;
        }
        if (lat.flips >= lat.total) {
          for (int s = 0; s < 2; ++s) {
            const Latency::S& ls = lat.s[s];
            if (ls.total_ms.empty()) {
              std::printf("p02-rx: latency stream %d: no answer (brightness step %.1f grey levels: does this camera "
                          "see the monitor?)\n", s, ls.step);
              continue;
            }
            double lo = 1e9, hi = 0, sum = 0, dsum = 0;
            for (double v : ls.total_ms) {
              lo = std::min(lo, v);
              hi = std::max(hi, v);
              sum += v;
            }
            for (double v : ls.display_ms) dsum += v;
            const double n = double(ls.total_ms.size());
            std::printf("p02-rx: latency stream %d: %zu of %d flips answered, screen to screen min %.0f ms, mean %.0f ms, "
                        "max %.0f ms; of it from the frame seen by the program to its buffer swap: mean %.0f ms; "
                        "brightness step %.0f grey levels\n", s, ls.total_ms.size(), lat.total - Latency::kLearn, lo, sum / n, hi, dsum / n,
                        ls.step);
          }
          std::fflush(stdout);
          lat.active = false;
          for (int s = 0; s < 2; ++s) st[s].measure = false;
        } else {
          lat.white   = !lat.white;
          lat.pending = true;
        }
      }
      dirty = true;  // the test draws every screen refresh
    }

    // Draw when there is a new frame or something changed; at least five times a second, so
    // "NO SIGNAL" appears when a stream stops.
    if (!fresh && !dirty && now - t_draw < 200) {
      usleep(500);
      continue;
    }
    if (!dump_now.empty()) {
      for (int s = 0; s < 2; ++s) {
        if (st[s].latest < 0 || st[s].imp_failed) continue;
        for (int half = 0; half < 2; ++half) {
          const std::string path = dump_now + std::to_string(s) + (half ? "-half.pgm" : "-full.pgm");
          const bool ok = gl.dump_camera(s, st[s].latest, half != 0, path);
          std::printf("p02-rx: dump of camera %d frame #%u %s %s\n", s, st[s].info.frame_number,
                      ok ? "written to" : "NOT written to", path.c_str());
        }
      }
      std::fflush(stdout);
      dump_now.clear();
    }
    std::string shot;
    if (!shot_now.empty()) shot.swap(shot_now);
    else if (!o.shot.empty() && drawn == 60) shot = o.shot;
    const double t0 = now_ms();
    if (lat.active) {
      char buf[64];
      std::snprintf(buf, sizeof buf, "LATENCY TEST %d / %d", lat.flips, lat.total);
      gl.begin();
      gl.rect(0, 0, float(gl.width()), float(gl.height()), lat.white ? Rgba{1, 1, 1, 1} : Rgba{0, 0, 0, 1});
      gl.text_shadow(10, float(gl.height()) - gl.line_height(0.5f) - 6, buf, 0.5f, {0.5f, 0.5f, 0.5f, 1});
      gl.end(shot, shot_step);
      const double t_swap = now_ms();
      for (int s = 0; s < 2; ++s) {
        Latency::S& ls = lat.s[s];
        if (!ls.seen) continue;
        ls.seen = false;
        ls.total_ms.push_back(t_swap - lat.t_flip);
        ls.display_ms.push_back(t_swap - ls.t_seen);
      }
      if (lat.pending) {  // this swap showed the new colour
        lat.pending = false;
        lat.t_flip  = t_swap;
        ++lat.flips;
        lat.rnd     = lat.rnd * 1664525u + 1013904223u;
        lat.t_next  = t_swap + 600 + double((lat.rnd >> 16) % 300);
        for (int s = 0; s < 2; ++s) {
          lat.s[s].waiting = lat.flips > Latency::kLearn && lat.s[s].step >= 3.0 && lat.s[s].before >= 0;
        }
      }
    } else {
      hud.link_up = pl.link_up();
      draw(gl, o, st, hud, shot, shot_step);
    }
    render_ms_sum += now_ms() - t0;
    t_draw = now_ms();
    dirty  = false;
    ++drawn;
    if (o.frames && drawn >= o.frames) break;
  }

  for (int s = 0; s < 2; ++s) st[s].ring.stop();
  if (ctl >= 0) ::close(ctl);
  std::printf("p02-rx: stopped after %" PRIu64 " screen frames; cam0 good %" PRIu64 ", cam1 good %" PRIu64 "\n", drawn,
              st[0].good, st[1].good);
  return 0;
}
