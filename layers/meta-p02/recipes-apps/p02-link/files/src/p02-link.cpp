// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ANADOLOGIC
// p02-link - link and video-transport test tool (hardware release 0.2).
//
// Hardware: VIVADO_2024.1/common/bd/video_bd.tcl (the same block design on both nodes); addresses,
// registers and frame formats: p02_format.h; PL access: p02_hw.hpp.
//
//   p02-link status                       link, DMAs and statistics of the packet layer
//   p02-link reset                        GT + Aurora reset sequence (after the Si5338 set-up)
//   p02-link loopback none|near-pcs|near-pma|far-pma|far-pcs      (then a reset)
//   p02-link clear                        reset of the packet layer: counters and frame IDs to 0
//   p02-link watch [seconds]              prints every change of the link with its time (default:
//                                         until Ctrl-C); can run next to p02-tx / p02-rx
//   p02-link hold <seconds>               link-loss test 1: holds the Aurora core of this node in
//                                         reset (its power_down input) for the given time. The
//                                         channel goes down on both nodes; the transmitter keeps
//                                         sending, so the lane of the other node stays up
//   p02-link dark <seconds>               link-loss test 2: holds the GT of this node in reset
//                                         (pma_init) for the given time: no data on the fibre from
//                                         this node, the receiver of the other node loses its lock
//                                         (the nearest that software gets to a pulled fibre)
//                                         hold and dark print the time until the channel is up
//                                         again and can run next to p02-tx / p02-rx
//   p02-link loop [options]               test frames out and back in on this board (GT loopback
//                                         or a fibre from TX to RX)
//   p02-link send [options]               test frames to the other board
//   p02-link recv [options]               test frames from the other board
//
//   -s bytes     frame size with the 64-byte information block (default 2013824 = 1624 x 1240 + 64)
//   -n frames    frames per stream (default 100)
//   -m mask      streams: 1 = stream 0, 2 = stream 1, 3 = both (default 3)
//   -r fps       frame rate per stream; 0 = as fast as possible (default 0)
//   -t ms        timeout for a frame (default 5000)
//   -b buffers   buffers in each receive ring (default 4)
//   -p step      send: a Mono8 test picture of camera size instead of the test pattern, so that
//                p02-rx shows it (a display test without cameras, also on one board with the GT
//                loopback). step = pixels the bar moves per frame; 0 = still picture
//   -o prefix    recv: write the first complete camera frame of each stream to <prefix><stream>.pgm
//   -d N         recv: keep every N-th pixel and line in that file (default 1)
//
// recv also takes camera frames (pixel format Mono8, from p02-tx): it checks the information block
// and the frame numbers, and shows the picture size and the mean grey value.
//
// A test frame has the layout of a camera frame: information block (pixel format "P02T"), then a
// xorshift64 sequence seeded from the stream and the frame number. The receiver regenerates and
// compares it, and checks the frame trailer that the depacketiser wrote.
// Runs as root (/dev/mem, /proc/self/pagemap); buffers come from the CMA dma-buf heap.

#include <csignal>
#include <string>

#include "p02_hw.hpp"

using namespace p02;

namespace {

volatile std::sig_atomic_t g_stop = 0;
void on_signal(int) { g_stop = 1; }

const char* const kStatusNames[10] = {"channel_up", "lane_up", "gt_pll_lock", "hard_err", "soft_err",
                                      "mmcm_not_locked", "gt_powergood", "link_reset_out",
                                      "sys_reset_out", "gt_reset_out"};

// ---------------------------------------------------------------------------------------------
// Test frames
uint64_t xorshift64(uint64_t& x) {
  x ^= x << 13;
  x ^= x >> 7;
  x ^= x << 17;
  return x;
}

uint64_t frame_seed(int stream, uint32_t number) {
  return 0x9E3779B97F4A7C15ULL ^ (uint64_t(stream + 1) << 56) ^ number;
}

void fill_frame(uint8_t* p, uint32_t bytes, int stream, uint32_t number) {
  p02_frame_info info{};
  info.magic         = P02_INFO_MAGIC;
  info.version       = P02_INFO_VERSION;
  info.info_bytes    = P02_INFO_BYTES;
  info.payload_bytes = bytes - P02_INFO_BYTES;
  info.pixel_format  = P02_PIXFMT_TEST;
  info.camera        = uint32_t(stream);
  info.frame_number  = number;
  info.tx_time_ns    = now_ns();
  std::memcpy(p, &info, sizeof info);
  uint64_t x = frame_seed(stream, number);
  uint32_t i = P02_INFO_BYTES;
  for (; i + 8 <= bytes; i += 8) {
    const uint64_t w = xorshift64(x);
    std::memcpy(p + i, &w, 8);
  }
  if (i < bytes) {
    const uint64_t w = xorshift64(x);
    std::memcpy(p + i, &w, bytes - i);
  }
}

// Test picture, Mono8 1624 x 1240 (the size of the cameras), the same on every board:
//   stream 0: grey ramp from left to right; stream 1: squares of 64 pixels
//   lines 100 .. 139: every second pixel white; lines 150 .. 189: every fourth pixel white
//   (these show at once when the GPU takes the wrong one of the four pixels in a texel)
//   white square of 48 pixels in the top-left corner, white frame of 2 pixels around the picture
//   a bar that moves by step pixels per frame: vertical on stream 0, horizontal on stream 1
constexpr int kPicW = 1624, kPicH = 1240;

uint8_t picture_pixel(int stream, int x, int y) {
  if (x < 2 || y < 2 || x >= kPicW - 2 || y >= kPicH - 2) return 255;
  if (x < 48 && y < 48) return 255;
  if (y >= 100 && y < 140) return (x & 1) ? 255 : 0;
  if (y >= 150 && y < 190) return (x & 3) == 0 ? 255 : 0;
  if (stream == 0) return uint8_t(x * 255 / (kPicW - 1));
  return (((x / 64) + (y / 64)) & 1) ? 200 : 60;
}

void fill_picture(uint8_t* p, int stream, uint32_t number, int step) {
  p02_frame_info info{};
  info.magic         = P02_INFO_MAGIC;
  info.version       = P02_INFO_VERSION;
  info.info_bytes    = P02_INFO_BYTES;
  info.payload_bytes = kPicW * kPicH;
  info.pixel_format  = P02_PIXFMT_MONO8;
  info.width         = kPicW;
  info.height        = kPicH;
  info.stride        = kPicW;
  info.camera        = uint32_t(stream);
  info.frame_number  = number;
  info.tx_time_ns    = now_ns();
  std::memcpy(p, &info, sizeof info);
  // the still part of the picture is computed once per stream and copied for every frame
  static std::vector<uint8_t> base[2];
  if (base[stream].empty()) {
    base[stream].resize(size_t(kPicW) * kPicH);
    for (int y = 0; y < kPicH; ++y)
      for (int x = 0; x < kPicW; ++x) base[stream][size_t(y) * kPicW + size_t(x)] = picture_pixel(stream, x, y);
  }
  uint8_t* px = p + P02_INFO_BYTES;
  std::memcpy(px, base[stream].data(), base[stream].size());
  if (step > 0) {
    if (stream == 0) {
      const int bx = int((uint64_t(number) * uint64_t(step)) % uint64_t(kPicW - 16));
      for (int y = 200; y < kPicH - 2; ++y) std::memset(px + y * kPicW + bx, 255, 16);
    } else {
      const int by = 200 + int((uint64_t(number) * uint64_t(step)) % uint64_t(kPicH - 220));
      std::memset(px + by * kPicW, 255, size_t(kPicW) * 16);
    }
  }
}

// Returns the number of wrong payload words (the last one may be a part of a word), or -1 when the
// information block is not that of a test frame of this stream and size.
long check_frame(const uint8_t* p, uint32_t bytes, int stream, uint32_t* number) {
  p02_frame_info info;
  if (bytes < P02_INFO_BYTES + 8) return -1;
  std::memcpy(&info, p, sizeof info);
  if (info.magic != P02_INFO_MAGIC || info.version != P02_INFO_VERSION || info.info_bytes != P02_INFO_BYTES
      || info.pixel_format != P02_PIXFMT_TEST || info.camera != uint32_t(stream)
      || info.payload_bytes != bytes - P02_INFO_BYTES) {
    return -1;
  }
  *number = info.frame_number;
  uint64_t x   = frame_seed(stream, info.frame_number);
  long     bad = 0;
  uint32_t i   = P02_INFO_BYTES;
  for (; i + 8 <= bytes; i += 8) {
    const uint64_t w = xorshift64(x);
    if (std::memcmp(p + i, &w, 8) != 0) ++bad;
  }
  if (i < bytes) {
    const uint64_t w = xorshift64(x);
    if (std::memcmp(p + i, &w, bytes - i) != 0) ++bad;
  }
  return bad;
}

const char* status_name(uint8_t st) {
  switch (st) {
    case P02_ST_COMPLETE:    return "COMPLETE";
    case P02_ST_ERR_GAP:     return "ERR_GAP";
    case P02_ST_ERR_RESTART: return "ERR_RESTART";
    case P02_ST_ERR_LINK:    return "ERR_LINK";
    case P02_ST_ERR_STALL:   return "ERR_STALL";
    default:                 return "unknown status";
  }
}

// Camera frame (p02-tx): information block of a Mono8 picture that fits the number of bytes.
bool camera_frame(const uint8_t* p, uint32_t bytes, int stream, p02_frame_info* info) {
  if (bytes < P02_INFO_BYTES + 8) return false;
  std::memcpy(info, p, sizeof *info);
  return info->magic == P02_INFO_MAGIC && info->version == P02_INFO_VERSION && info->info_bytes == P02_INFO_BYTES
         && info->pixel_format == P02_PIXFMT_MONO8 && info->camera == uint32_t(stream)
         && info->payload_bytes == bytes - P02_INFO_BYTES && info->stride >= info->width
         && uint64_t(info->stride) * info->height == info->payload_bytes;
}

// Binary PGM (grey map) of every step-th pixel and line.
bool write_pgm(const std::string& path, const uint8_t* pixels, const p02_frame_info& info, unsigned step) {
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return false;
  const unsigned w = (info.width + step - 1) / step, h = (info.height + step - 1) / step;
  std::fprintf(f, "P5\n%u %u\n255\n", w, h);
  for (unsigned y = 0; y < info.height; y += step) {
    const uint8_t* line = pixels + size_t(y) * info.stride;
    for (unsigned x = 0; x < info.width; x += step) std::fputc(line[x], f);
  }
  return std::fclose(f) == 0;
}

// ---------------------------------------------------------------------------------------------
void print_stats(const Pl& pl) {
  const Regs& g = pl.regs;
  const uint32_t fmt = g.rd(P02_REG_FORMAT);
  std::printf("packet layer: format version %u, %u payload words per packet%s\n", fmt & 0xf, fmt >> 16,
              (g.rd(P02_REG_CTRL) & P02_REGS_CTRL_RESET) ? ", HELD IN RESET" : "");
  std::printf("  tx stream 0: frames %u, packets %u    tx stream 1: frames %u, packets %u\n",
              g.rd(P02_REG_TX0_FRAMES), g.rd(P02_REG_TX0_PACKETS), g.rd(P02_REG_TX1_FRAMES), g.rd(P02_REG_TX1_PACKETS));
  std::printf("  mux: packets sent %u, thrown away while the link was down %u\n",
              g.rd(P02_REG_MUX_SENT), g.rd(P02_REG_MUX_DISCARDED));
  std::printf("  rx: packets removed: CRC %u, format %u, FIFO full %u; link-down events %u\n",
              g.rd(P02_REG_RX_CRC_ERR), g.rd(P02_REG_RX_FMT_ERR), g.rd(P02_REG_RX_OVF_DROP), g.rd(P02_REG_RX_LINK_DOWN));
  for (uint32_t s = 0; s < 2; ++s) {
    const uint32_t o = s * P02_REG_RX_STREAM_STEP;
    std::printf("  rx stream %u: packets %u, frames complete %u, closed with error %u, packets lost %u, "
                "skipped %u, last frame ID %u, stalls %u\n", s,
                g.rd(P02_REG_RX0_PACKETS + o), g.rd(P02_REG_RX0_FRAMES_OK + o), g.rd(P02_REG_RX0_FRAMES_ERR + o),
                g.rd(P02_REG_RX0_LOST_PACKETS + o), g.rd(P02_REG_RX0_DROPPED + o),
                g.rd(P02_REG_RX0_LAST_FRAME + o), g.rd(P02_REG_RX0_STALLS + o));
  }
}

void print_status(const Pl& pl) {
  const uint32_t v = pl.hw_version(), st = pl.link(), ctrl = pl.ctrl.rd(GPIO_DATA);
  std::printf("node %c, hardware %u.%u.%u\n", pl.node(), v >> 16, (v >> 8) & 0xff, v & 0xff);
  std::printf("link_status 0x%03x:", st);
  for (int i = 0; i < 10; ++i) std::printf(" %s=%u", kStatusNames[i], (st >> i) & 1);
  std::printf("\nlink_ctrl   0x%02x: pma_init=%u reset_pb=%u loopback=%u power_down=%u\n", ctrl,
              ctrl & 1, (ctrl >> 1) & 1, (ctrl & P02_CTRL_LOOPBACK_MASK) >> P02_CTRL_LOOPBACK_SHIFT,
              (ctrl >> 5) & 1);
  const char* state = (st & P02_LINK_CHANNEL_UP) ? "UP"
                      : !(st & P02_LINK_PLL_LOCK) ? "DOWN (GT PLL not locked: Si5338 clock missing? run p02-si5338 program)"
                      : (ctrl & (P02_CTRL_PMA_INIT | P02_CTRL_RESET_PB)) ? "DOWN (held in reset: run p02-link reset)"
                      : "DOWN (no partner: fibre, SFP+ modules, other node?)";
  std::printf("link: %s\n", state);
  std::printf("dma status: tx0 0x%08x  tx1 0x%08x  rx0 0x%08x  rx1 0x%08x\n", pl.tx[0].rd(MM2S_DMASR),
              pl.tx[1].rd(MM2S_DMASR), pl.rx[0].rd(S2MM_DMASR), pl.rx[1].rd(S2MM_DMASR));
  print_stats(pl);
}

// ---------------------------------------------------------------------------------------------
struct Args {
  uint32_t bytes      = P02_INFO_BYTES + 1624 * 1240;
  uint32_t frames     = 100;
  unsigned mask       = 3;
  double   fps        = 0;
  int      timeout_ms = 5000;
  unsigned buffers    = 4;
  std::string out_prefix;
  unsigned    decimate = 1;
  int         picture  = -1;   // >= 0: send the Mono8 test picture, bar step per frame
};

Args parse(int argc, char** argv, int first) {
  Args a;
  for (int i = first; i < argc; ++i) {
    const std::string o = argv[i];
    auto val = [&]() -> const char* {
      if (i + 1 >= argc) die("%s needs a value", o.c_str());
      return argv[++i];
    };
    if (o == "-s") a.bytes = uint32_t(std::strtoul(val(), nullptr, 0));
    else if (o == "-n") a.frames = uint32_t(std::strtoul(val(), nullptr, 0));
    else if (o == "-m") a.mask = unsigned(std::strtoul(val(), nullptr, 0));
    else if (o == "-r") a.fps = std::strtod(val(), nullptr);
    else if (o == "-t") a.timeout_ms = int(std::strtol(val(), nullptr, 0));
    else if (o == "-b") a.buffers = unsigned(std::strtoul(val(), nullptr, 0));
    else if (o == "-p") a.picture = int(std::strtol(val(), nullptr, 0));
    else if (o == "-o") a.out_prefix = val();
    else if (o == "-d") a.decimate = unsigned(std::strtoul(val(), nullptr, 0));
    else die("unknown option %s", o.c_str());
  }
  if (a.bytes < P02_INFO_BYTES + 8 || a.bytes > (32u << 20)) die("-s: frame size %u .. %u bytes", P02_INFO_BYTES + 8, 32u << 20);
  if (a.mask < 1 || a.mask > 3) die("-m: 1, 2 or 3");
  if (a.fps < 0 || a.fps > 1000) die("-r: 0 .. 1000 frames per second");
  if (a.decimate < 1 || a.decimate > 64) die("-d: 1 .. 64");
  if (a.picture >= 0) a.bytes = P02_INFO_BYTES + kPicW * kPicH;
  return a;
}

bool use(const Args& a, int s) { return a.mask & (1u << s); }

// Frame data comes in whole 64-bit words, then the trailer.
uint32_t transfer_bytes(uint32_t frame_bytes) { return ((frame_bytes + 7u) & ~7u) + P02_TRAILER_BYTES; }

// Result of the check of one received transfer
struct Verdict {
  bool     complete = false;   // trailer COMPLETE and data correct
  bool     aborted  = false;   // trailer with an error status
  bool     broken   = false;   // no trailer, wrong trailer or wrong data
  bool     camera   = false;   // a camera frame (Mono8), not a test frame
  uint32_t number   = 0;       // frame number from the information block
  uint32_t frame_id = 0;       // frame ID from the trailer
  p02_frame_info info{};       // of a camera frame
};

Verdict check_transfer(const RxFrame& f, int stream, bool quiet = false) {
  Verdict v;
  const p02_frame_trailer* t = f.trailer;
  if (!t || t->magic != P02_TRAILER_MAGIC || t->stream != stream || t->zero != 0) {
    if (!quiet) {
      std::printf("stream %d buffer %u: no valid trailer (descriptor status 0x%08x, %u bytes)\n", stream,
                  f.index, f.status, f.bytes);
    }
    v.broken = true;
    return v;
  }
  v.frame_id = t->frame_id;
  if (t->status != P02_ST_COMPLETE) {
    if (!quiet) {
      std::printf("stream %d frame ID %u: %s after %u bytes\n", stream, t->frame_id, status_name(t->status),
                  t->frame_bytes);
    }
    v.aborted = true;
    return v;
  }
  if (f.bytes != transfer_bytes(t->frame_bytes)) {
    std::printf("stream %d frame ID %u: COMPLETE with %u bytes, but the DMA wrote %u\n", stream, t->frame_id,
                t->frame_bytes, f.bytes);
    v.broken = true;
    return v;
  }
  if (camera_frame(f.data, t->frame_bytes, stream, &v.info)) {
    v.camera   = true;
    v.number   = v.info.frame_number;
    v.complete = true;
    return v;
  }
  const long bad = check_frame(f.data, t->frame_bytes, stream, &v.number);
  if (bad != 0) {
    if (bad < 0) std::printf("stream %d frame ID %u: not a test frame or camera frame of this stream\n", stream, t->frame_id);
    else std::printf("stream %d frame ID %u (number %u): %ld wrong words\n", stream, t->frame_id, v.number, bad);
    v.broken = true;
    return v;
  }
  v.complete = true;
  return v;
}

void pace(double fps, double t0_ms, uint32_t n) {
  if (fps <= 0) return;
  const double due = t0_ms + 1000.0 * double(n) / fps;
  const double now = now_ms();
  if (due > now) usleep(useconds_t((due - now) * 1000.0));
}

// ---------------------------------------------------------------------------------------------
int run_loop(Pl& pl, const Args& a) {
  if (!pl.link_up()) die("link is down (p02-link status)");
  CmaBuffer txbuf[2];
  TxDma     tx[2];
  RxRing    rx[2];
  for (int s = 0; s < 2; ++s) {
    tx[s].r = pl.tx[s];
    rx[s].r = pl.rx[s];
    rx[s].stop();
    tx[s].reset();
    if (use(a, s)) {
      txbuf[s].alloc(a.bytes);
      rx[s].alloc(a.buffers, transfer_bytes(a.bytes));
    }
  }
  pl.packet_layer_reset();
  for (int s = 0; s < 2; ++s)
    if (use(a, s)) rx[s].start();

  uint64_t good[2] = {0, 0}, bad[2] = {0, 0};
  double   lat_min = 1e9, lat_max = 0, lat_sum = 0;
  uint64_t lat_n = 0;
  const double t0 = now_ms();
  for (uint32_t n = 0; n < a.frames; ++n) {
    pace(a.fps, t0, n);
    for (int s = 0; s < 2; ++s) {
      if (!use(a, s)) continue;
      fill_frame(txbuf[s].virt, a.bytes, s, n);
      txbuf[s].to_pl(a.bytes);
    }
    double t_start[2] = {0, 0};
    for (int s = 0; s < 2; ++s) {
      if (!use(a, s)) continue;
      t_start[s] = now_ms();
      tx[s].start(txbuf[s].phys, a.bytes);
    }
    for (int s = 0; s < 2; ++s) {
      if (!use(a, s)) continue;
      if (int r = tx[s].wait(a.timeout_ms)) {
        die("frame %u stream %d: frame-read DMA %s, DMASR 0x%08x", n, s, r == 1 ? "timeout" : "error", tx[s].sr());
      }
    }
    for (int s = 0; s < 2; ++s) {
      if (!use(a, s)) continue;
      RxFrame f;
      const double t_wait = now_ms();
      while (!rx[s].poll(f)) {
        if (now_ms() - t_wait > a.timeout_ms) {
          std::printf("frame %u stream %d: nothing received (rx DMASR 0x%08x)\n", n, s, rx[s].sr());
          print_status(pl);
          return 2;
        }
      }
      const double  lat = now_ms() - t_start[s];
      const Verdict v   = check_transfer(f, s);
      if (v.complete && v.number == n && v.frame_id == n) {
        ++good[s];
        lat_min = lat < lat_min ? lat : lat_min;
        lat_max = lat > lat_max ? lat : lat_max;
        lat_sum += lat;
        ++lat_n;
      } else {
        if (v.complete) std::printf("frame %u stream %d: got number %u, frame ID %u\n", n, s, v.number, v.frame_id);
        ++bad[s];
      }
      rx[s].release();
    }
  }
  const double ms     = now_ms() - t0;
  const int    nstr   = (use(a, 0) ? 1 : 0) + (use(a, 1) ? 1 : 0);
  const bool   failed = bad[0] || bad[1];
  std::printf("loop: %u frames x %u bytes on %d stream(s): good %" PRIu64 " / %" PRIu64 ", bad %" PRIu64 " / %" PRIu64
              ", %.1f ms, %.2f Gbit/s\n", a.frames, a.bytes, nstr, good[0], good[1], bad[0], bad[1], ms,
              double(a.frames) * nstr * a.bytes * 8 / (ms * 1e6));
  if (lat_n) {
    std::printf("time from DMA start to frame in memory: min %.2f ms, average %.2f ms, max %.2f ms\n", lat_min,
                lat_sum / double(lat_n), lat_max);
  }
  print_stats(pl);
  return failed ? 2 : 0;
}

int run_send(Pl& pl, const Args& a) {
  if (!pl.link_up()) die("link is down (p02-link status)");
  CmaBuffer txbuf[2];
  TxDma     tx[2];
  for (int s = 0; s < 2; ++s) {
    tx[s].r = pl.tx[s];
    tx[s].reset();
    if (use(a, s)) txbuf[s].alloc(a.bytes);
  }
  const double t0 = now_ms();
  for (uint32_t n = 0; n < a.frames; ++n) {
    pace(a.fps, t0, n);
    for (int s = 0; s < 2; ++s) {
      if (!use(a, s)) continue;
      if (a.picture >= 0) fill_picture(txbuf[s].virt, s, n, a.picture);
      else fill_frame(txbuf[s].virt, a.bytes, s, n);
      txbuf[s].to_pl(a.bytes);
    }
    for (int s = 0; s < 2; ++s)
      if (use(a, s)) tx[s].start(txbuf[s].phys, a.bytes);
    for (int s = 0; s < 2; ++s) {
      if (!use(a, s)) continue;
      if (int r = tx[s].wait(a.timeout_ms)) {
        die("frame %u stream %d: frame-read DMA %s, DMASR 0x%08x", n, s, r == 1 ? "timeout" : "error", tx[s].sr());
      }
    }
  }
  const double ms   = now_ms() - t0;
  const int    nstr = (use(a, 0) ? 1 : 0) + (use(a, 1) ? 1 : 0);
  std::printf("send: %u frames x %u bytes on %d stream(s) in %.1f ms (%.1f frames/s per stream, %.2f Gbit/s)\n",
              a.frames, a.bytes, nstr, ms, a.frames * 1000.0 / ms, double(a.frames) * nstr * a.bytes * 8 / (ms * 1e6));
  std::printf("  tx stream 0: frames %u, packets %u    tx stream 1: frames %u, packets %u    mux: sent %u, thrown away %u\n",
              pl.regs.rd(P02_REG_TX0_FRAMES), pl.regs.rd(P02_REG_TX0_PACKETS), pl.regs.rd(P02_REG_TX1_FRAMES),
              pl.regs.rd(P02_REG_TX1_PACKETS), pl.regs.rd(P02_REG_MUX_SENT), pl.regs.rd(P02_REG_MUX_DISCARDED));
  return 0;
}

int run_recv(Pl& pl, const Args& a) {
  RxRing rx[2];
  for (int s = 0; s < 2; ++s) {
    rx[s].r = pl.rx[s];
    rx[s].stop();
    if (use(a, s)) rx[s].alloc(a.buffers, transfer_bytes(a.bytes));
  }
  pl.packet_layer_reset();
  for (int s = 0; s < 2; ++s)
    if (use(a, s)) rx[s].start();
  std::printf("recv: waiting for frames (ring of %u buffers per stream)\n", a.buffers);
  std::fflush(stdout);

  uint64_t good[2] = {0, 0}, aborted[2] = {0, 0}, broken[2] = {0, 0}, missing[2] = {0, 0}, total[2] = {0, 0};
  uint64_t cam_frames[2] = {0, 0};
  double   t_first_s[2] = {0, 0}, t_last_s[2] = {0, 0}, mean_sum[2] = {0, 0};
  p02_frame_info last_info[2] = {};
  bool     saved[2] = {false, false};
  int64_t  last_number[2] = {-1, -1};
  uint64_t bytes = 0;
  double   t_first = 0, t_last = now_ms();
  bool     got_any = false;
  for (;;) {
    bool done = true, progress = false;
    for (int s = 0; s < 2; ++s) {
      if (!use(a, s)) continue;
      if (total[s] < a.frames) done = false;
      RxFrame f;
      while (total[s] < a.frames && rx[s].poll(f)) {
        const Verdict v = check_transfer(f, s);
        if (!got_any) { t_first = now_ms(); got_any = true; }
        ++total[s];
        if (v.complete) {
          ++good[s];
          bytes += f.trailer->frame_bytes;
          if (last_number[s] >= 0 && int64_t(v.number) != last_number[s] + 1) {
            missing[s] += uint64_t(int64_t(v.number) - last_number[s] - 1);
          }
          last_number[s] = v.number;
          if (good[s] == 1) t_first_s[s] = now_ms();
          t_last_s[s] = now_ms();
          if (v.camera) {
            ++cam_frames[s];
            last_info[s] = v.info;
            const uint8_t* px = f.data + P02_INFO_BYTES;
            // mean grey value from every 16th pixel of every 16th line: shows that the picture is alive
            uint64_t sum = 0, cnt = 0;
            for (unsigned y = 0; y < v.info.height; y += 16)
              for (unsigned x = 0; x < v.info.width; x += 16) { sum += px[size_t(y) * v.info.stride + x]; ++cnt; }
            mean_sum[s] += cnt ? double(sum) / double(cnt) : 0;
            if (!a.out_prefix.empty() && !saved[s]) {
              const std::string path = a.out_prefix + std::to_string(s) + ".pgm";
              saved[s] = write_pgm(path, px, v.info, a.decimate);
              std::printf("stream %d: frame number %u %s %s\n", s, v.number, saved[s] ? "written to" : "NOT written to",
                          path.c_str());
            }
          }
        } else if (v.aborted) {
          ++aborted[s];
        } else {
          ++broken[s];
        }
        rx[s].release();
        progress = true;
      }
    }
    if (done) break;
    if (progress) {
      t_last = now_ms();
    } else if (now_ms() - t_last > (got_any ? a.timeout_ms : a.timeout_ms * 6.0)) {
      std::printf("recv: timeout, no frame for %d ms\n", got_any ? a.timeout_ms : a.timeout_ms * 6);
      break;
    }
  }
  const double ms = t_last - t_first;
  for (int s = 0; s < 2; ++s) {
    if (!use(a, s)) continue;
    std::printf("recv stream %d: %" PRIu64 " transfers: good %" PRIu64 ", closed with error %" PRIu64 ", broken %" PRIu64
                ", missing by frame number %" PRIu64 ", ring overruns %" PRIu64 "\n", s, total[s], good[s], aborted[s],
                broken[s], missing[s], rx[s].overruns);
    if (good[s] > 1) {
      std::printf("recv stream %d: %.2f frames/s", s, double(good[s] - 1) * 1000.0 / (t_last_s[s] - t_first_s[s]));
      if (cam_frames[s]) {
        std::printf(", %" PRIu64 " camera frames Mono8 %ux%u, mean grey value %.1f, last camera frame ID %" PRIu64,
                    cam_frames[s], unsigned(last_info[s].width), unsigned(last_info[s].height),
                    mean_sum[s] / double(cam_frames[s]), uint64_t(last_info[s].camera_frame_id));
      }
      std::printf("\n");
    }
  }
  if (got_any && ms > 0) std::printf("recv: %.2f Gbit/s after the first frame\n", double(bytes) * 8 / (ms * 1e6));
  print_stats(pl);
  bool ok = true;
  for (int s = 0; s < 2; ++s) {
    if (use(a, s) && (good[s] != a.frames || aborted[s] || broken[s] || missing[s])) ok = false;
  }
  return ok ? 0 : 2;
}

void usage() {
  std::puts("usage: p02-link status | reset | clear | loopback none|near-pcs|near-pma|far-pma|far-pcs\n"
            "       p02-link watch [seconds] | hold <seconds> | dark <seconds>\n"
            "       p02-link loop [-s bytes] [-n frames] [-m mask] [-r fps] [-t timeout_ms] [-b buffers]\n"
            "       p02-link send [-s bytes] [-n frames] [-m mask] [-r fps] [-t timeout_ms] [-p step]\n"
            "       p02-link recv [-s bytes] [-n frames] [-m mask] [-t timeout_ms] [-b buffers] [-o prefix] [-d N]\n"
            "frame size default 2013824 bytes (1624 x 1240 + 64), 100 frames, both streams");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) { usage(); return 1; }
  const std::string cmd = argv[1];
  if (cmd == "-h" || cmd == "--help") { usage(); return 0; }
  Pl pl;
  pl.open();
  if (cmd == "status") { print_status(pl); return 0; }
  if (cmd == "reset" || cmd == "loopback") {
    if (cmd == "loopback") {
      if (argc < 3) die("loopback needs a mode");
      // GTHE4 LOOPBACK codes (UG576): 000 normal, 001 near-end PCS, 010 near-end PMA,
      // 100 far-end PMA, 110 far-end PCS
      const std::string m = argv[2];
      const uint32_t code = m == "none" ? 0 : m == "near-pcs" ? 1 : m == "near-pma" ? 2 : m == "far-pma" ? 4
                          : m == "far-pcs" ? 6 : 99;
      if (code == 99) die("unknown loopback mode %s", m.c_str());
      const uint32_t c = pl.ctrl.rd(GPIO_DATA) & ~P02_CTRL_LOOPBACK_MASK;
      pl.ctrl.wr(GPIO_DATA, c | (code << P02_CTRL_LOOPBACK_SHIFT));
    }
    const double ms = pl.link_reset();
    if (ms >= 0) std::printf("channel up after %.0f ms\n", ms);
    else std::printf("channel not up after 3 s\n");
    print_status(pl);
    return (cmd == "loopback" || pl.link_up()) ? 0 : 2;
  }
  if (cmd == "clear") {
    pl.packet_layer_reset();
    print_stats(pl);
    return 0;
  }
  if (cmd == "watch") {
    const double seconds = argc > 2 ? std::strtod(argv[2], nullptr) : 0;
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    LinkWatch watch;
    watch.start(pl);
    const double t0 = now_ms();
    double       t_down = pl.link_up() ? -1 : t0;
    std::printf("%10.3f s  link %s (status 0x%03x)\n", 0.0, pl.link_up() ? "UP" : "DOWN", pl.link());
    std::fflush(stdout);
    while (!g_stop && (seconds <= 0 || now_ms() - t0 < seconds * 1000)) {
      LinkWatch::Event e;
      while (watch.pop(e)) {
        if (e.up && t_down >= 0) {
          std::printf("%10.3f s  link UP after %.0f ms (status 0x%03x)\n", (e.t_ms - t0) / 1000, e.t_ms - t_down, e.status);
        } else {
          std::printf("%10.3f s  link %s (status 0x%03x)\n", (e.t_ms - t0) / 1000, e.up ? "UP" : "DOWN", e.status);
        }
        if (!e.up) t_down = e.t_ms;
        std::fflush(stdout);
      }
      sleep_ms(20);
    }
    return 0;
  }
  if (cmd == "hold" || cmd == "dark") {
    if (argc < 3) die("%s needs a time in seconds", cmd.c_str());
    const double seconds = std::strtod(argv[2], nullptr);
    if (seconds < 0.1 || seconds > 3600) die("%s: 0.1 .. 3600 seconds", cmd.c_str());
    const uint32_t c = pl.ctrl.rd(GPIO_DATA) & ~(P02_CTRL_POWER_DOWN | P02_CTRL_RESET_PB | P02_CTRL_PMA_INIT);
    double t0 = 0;
    if (cmd == "hold") {
      std::printf("link %s; Aurora core in reset for %.1f s (the transmitter keeps sending)\n",
                  pl.link_up() ? "UP" : "DOWN", seconds);
      std::fflush(stdout);
      pl.ctrl.wr(GPIO_DATA, c | P02_CTRL_POWER_DOWN);
      sleep_ms(int(seconds * 1000));
      pl.ctrl.wr(GPIO_DATA, c);
      t0 = now_ms();
    } else {
      // The reset sequence of Pl::link_reset() with a long GT reset in the middle
      std::printf("link %s; GT in reset for %.1f s (no data on the fibre from this node)\n",
                  pl.link_up() ? "UP" : "DOWN", seconds);
      std::fflush(stdout);
      pl.ctrl.wr(GPIO_DATA, c | P02_CTRL_RESET_PB);
      sleep_ms(10);
      pl.ctrl.wr(GPIO_DATA, c | P02_CTRL_RESET_PB | P02_CTRL_PMA_INIT);
      sleep_ms(int(seconds * 1000));
      pl.ctrl.wr(GPIO_DATA, c | P02_CTRL_RESET_PB);  // the GT starts again
      t0 = now_ms();
      sleep_ms(100);
      pl.ctrl.wr(GPIO_DATA, c);
    }
    while (!pl.link_up() && now_ms() - t0 < 10000) usleep(500);
    if (pl.link_up()) {
      std::printf("channel up %.0f ms after the %s (status 0x%03x)\n", now_ms() - t0,
                  cmd == "hold" ? "core reset was released" : "GT reset was released", pl.link());
      return 0;
    }
    std::printf("channel not up after 10 s (status 0x%03x): try p02-link reset\n", pl.link());
    return 2;
  }
  if (cmd == "loop") return run_loop(pl, parse(argc, argv, 2));
  if (cmd == "send") return run_send(pl, parse(argc, argv, 2));
  if (cmd == "recv") return run_recv(pl, parse(argc, argv, 2));
  usage();
  return 1;
}
