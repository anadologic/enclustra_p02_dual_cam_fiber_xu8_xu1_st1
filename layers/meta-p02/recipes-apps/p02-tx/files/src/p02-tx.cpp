// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ANADOLOGIC
// p02-tx - Node A: two GigE Vision cameras -> video transport over the fibre.
//
//   camera (GVSP) -> Aravis -> frame in CMA memory -> dma_tx0 / dma_tx1 -> packetiser -> Aurora
//
// One thread per camera, each with its own Aravis stream and its own frame-read DMA (hardware 0.2,
// VIVADO_2024.1/VIDEO_TRANSPORT.md). No copy: the Aravis buffers are CMA memory with 64 bytes of
// room in front of the image. Aravis writes the image there, this program writes the frame
// information block (p02_format.h) into the 64 bytes, and the DMA reads both as one frame.
//
//   p02-tx [--cam0 <id | IP>] [--cam1 <id | IP>] [--mask 1|2|3] [--fps N] [--exposure auto|keep|<us>]
//          [--gain auto|keep|<value>] [--packet-size bytes] [--buffers N] [--frames N] [--stats seconds]
//          [--no-irq-affinity] [--packet-socket] [--diag]
//
//   --cam0 / --cam1   camera of stream 0 / 1 (default 192.168.10.2 / 192.168.11.2)
//   --mask            streams to run: 1 = stream 0, 2 = stream 1, 3 = both (default 3)
//   --fps             frame rate (default 30)
//   --exposure        auto (default: the camera sets it, continuously), keep (leave the camera as
//                     it is) or a time in microseconds
//   --gain            auto (default), keep, or a value in the unit of the camera
//   --packet-size     GVSP packet size; default: the largest packet that reaches the board
//   --buffers         Aravis buffers per camera (default 6)
//   --frames          stop after N frames per camera (default 0 = run until SIGINT / SIGTERM)
//   --stats           seconds between two status lines (default 1)
//   --no-irq-affinity leave the Ethernet interrupts where they are
//   --packet-socket   use the Aravis packet socket (less CPU, but it can lose the first frames of
//                     the stream that starts second: see the comment at arv_camera_create_stream)
//   --diag            for the first 6 s after a camera was opened, once a second: where the loop
//                     spent its time and the counters of the Aravis stream
//
// CPU use: the thread of stream n and its Aravis receive thread run on CPU n, and the interrupt of
// the Ethernet port of that camera (eth0 for stream 0, eth1 for stream 1) is moved to the same
// CPU. By default Linux handles the interrupts of both ports on CPU 0. This only balances the
// load (measured: 24 % / 24 % instead of 36 % / 20 %); no frames were lost in either case.
//
// A camera that gives no frame for 3 s is closed and opened again, without stopping the other one.
// Every change of the link is written to the log with its time (LinkWatch, 1 ms):
//   p02-tx: link DOWN (status 0x144)
//   p02-tx: link UP after 4003 ms; 59532 packets were thrown away
// Link down: the PL throws the packets away, so this program keeps its rate; the status line shows
// the link and the number of packets thrown away. Runs as root (/dev/mem, CMA memory).

#include <arv.h>
#include <pthread.h>
#include <sched.h>

#include <algorithm>
#include <atomic>
#include <csignal>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "p02_hw.hpp"

using namespace p02;

namespace {

std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop = true; }

constexpr double kAuto = -1, kKeep = -2;

struct Options {
  std::string cam[2]      = {"192.168.10.2", "192.168.11.2"};
  unsigned    mask        = 3;
  double      fps         = 30;
  double      exposure_us = kAuto;   // kAuto, kKeep or a time in microseconds
  double      gain        = kAuto;   // kAuto, kKeep or a value
  int         packet_size = 0;
  unsigned    buffers     = 6;
  uint64_t    frames      = 0;
  double      stats_s     = 1;
  bool        irq_affinity = true;
  bool        diag         = false;
  bool        packet_socket = false;
};

std::string str(const char* s) { return s ? s : ""; }

// Prints the Aravis error (if any), clears it, and tells whether there was one.
bool failed(GError*& e, const char* what, int stream) {
  if (!e) return false;
  std::fprintf(stderr, "p02-tx: stream %d: %s: %s\n", stream, what, e->message);
  g_clear_error(&e);
  return true;
}

// Moves the interrupt of a network interface to one CPU (/proc/irq/<n>/smp_affinity).
bool set_irq_cpu(const char* ifname, unsigned cpu) {
  FILE* f = std::fopen("/proc/interrupts", "r");
  if (!f) return false;
  char line[512];
  int  irq = -1;
  const size_t len = std::strlen(ifname);
  while (std::fgets(line, sizeof line, f)) {
    // the interface name is the last word of its line
    size_t n = std::strlen(line);
    while (n && (line[n - 1] == '\n' || line[n - 1] == ' ')) line[--n] = '\0';
    if (n > len && std::strcmp(line + n - len, ifname) == 0 && line[n - len - 1] == ' ') {
      irq = std::atoi(line);
      break;
    }
  }
  std::fclose(f);
  if (irq < 0) return false;
  char path[64];
  std::snprintf(path, sizeof path, "/proc/irq/%d/smp_affinity", irq);
  f = std::fopen(path, "w");
  if (!f) return false;
  std::fprintf(f, "%x\n", 1u << cpu);
  return std::fclose(f) == 0;
}

// ---------------------------------------------------------------------------------------------
class CameraTx {
 public:
  CameraTx(int stream, const Options& o, Pl& pl) : stream_(stream), opt_(o) { tx_.r = pl.tx[stream]; }
  int stream() const { return stream_; }

  // statistics, read by the main thread
  std::atomic<uint64_t> sent{0};        // frames given to the DMA and taken by it
  std::atomic<uint64_t> bad{0};         // Aravis buffers that were not a complete image
  std::atomic<uint64_t> dma_errors{0};
  std::atomic<uint64_t> reopened{0};
  std::atomic<uint64_t> dma_us_sum{0};  // time of the DMA transfers
  std::atomic<uint64_t> missing{0};     // GVSP packets missing (Aravis)
  std::atomic<uint64_t> resent{0};
  std::atomic<uint64_t> underruns{0};   // frames lost because no Aravis buffer was free
  std::atomic<bool>     open_ok{false};
  std::string           label;

  void run() {
    // Camera thread and (created by it) the Aravis receive thread of this camera on one core
    const long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    if (ncpu > 1) {
      cpu_set_t set;
      CPU_ZERO(&set);
      CPU_SET(unsigned(stream_) % unsigned(ncpu), &set);
      pthread_setaffinity_np(pthread_self(), sizeof set, &set);
    }
    while (!g_stop) {
      if (!open()) {
        close();
        for (int i = 0; i < 20 && !g_stop; ++i) sleep_ms(100);
        continue;
      }
      open_ok = true;
      stream_loop();
      open_ok = false;
      close();
      if (!g_stop) ++reopened;
    }
  }

 private:
  int            stream_;
  const Options& opt_;
  TxDma          tx_;
  ArvCamera*     cam_ = nullptr;
  ArvStream*     str_ = nullptr;
  int            width_ = 0, height_ = 0;
  size_t         payload_ = 0;
  uint32_t       number_  = 0;   // frame number in the information block
  std::vector<CmaBuffer> mem_;   // information block + image, one per Aravis buffer

  bool open() {
    GError* e = nullptr;
    cam_ = arv_camera_new(opt_.cam[stream_].c_str(), &e);
    if (failed(e, ("cannot open camera " + opt_.cam[stream_]).c_str(), stream_) || !cam_) return false;
    label = str(arv_camera_get_model_name(cam_, nullptr)) + " " + str(arv_camera_get_device_serial_number(cam_, nullptr));

    arv_camera_stop_acquisition(cam_, nullptr);  // a camera left running by a killed program
    arv_camera_set_pixel_format(cam_, ARV_PIXEL_FORMAT_MONO_8, &e);
    if (failed(e, "Mono8", stream_)) return false;
    arv_camera_set_region(cam_, 0, 0, -1, -1, nullptr);  // the whole sensor
    int x = 0, y = 0;
    arv_camera_get_region(cam_, &x, &y, &width_, &height_, &e);
    if (failed(e, "region", stream_)) return false;
    arv_camera_set_acquisition_mode(cam_, ARV_ACQUISITION_MODE_CONTINUOUS, &e);
    failed(e, "acquisition mode", stream_);
    arv_camera_clear_triggers(cam_, &e);  // a camera left in trigger mode would never send a frame
    failed(e, "trigger off", stream_);
    std::string expo = "as the camera has it", gain = "as the camera has it";
    if (opt_.exposure_us >= 0) {
      if (arv_camera_is_exposure_auto_available(cam_, nullptr)) arv_camera_set_exposure_time_auto(cam_, ARV_AUTO_OFF, nullptr);
      arv_camera_set_exposure_time(cam_, opt_.exposure_us, &e);
      if (!failed(e, "exposure time", stream_)) expo = std::to_string(int(arv_camera_get_exposure_time(cam_, nullptr))) + " us";
    } else if (opt_.exposure_us == kAuto && arv_camera_is_exposure_auto_available(cam_, nullptr)) {
      arv_camera_set_exposure_time_auto(cam_, ARV_AUTO_CONTINUOUS, &e);
      if (!failed(e, "exposure auto", stream_)) expo = "auto";
    }
    if (opt_.gain >= 0) {
      if (arv_camera_is_gain_auto_available(cam_, nullptr)) arv_camera_set_gain_auto(cam_, ARV_AUTO_OFF, nullptr);
      arv_camera_set_gain(cam_, opt_.gain, &e);
      if (!failed(e, "gain", stream_)) gain = std::to_string(arv_camera_get_gain(cam_, nullptr)).substr(0, 5);
    } else if (opt_.gain == kAuto && arv_camera_is_gain_auto_available(cam_, nullptr)) {
      arv_camera_set_gain_auto(cam_, ARV_AUTO_CONTINUOUS, &e);
      if (!failed(e, "gain auto", stream_)) gain = "auto";
    }
    double fps = opt_.fps;
    if (arv_camera_is_frame_rate_available(cam_, nullptr)) {
      arv_camera_set_frame_rate(cam_, opt_.fps, &e);
      failed(e, "frame rate", stream_);
      fps = arv_camera_get_frame_rate(cam_, &e);
      g_clear_error(&e);
    }
    unsigned packet = 0;
    if (arv_camera_is_gv_device(cam_)) {
      if (opt_.packet_size > 0) arv_camera_gv_set_packet_size(cam_, opt_.packet_size, &e);
      else arv_camera_gv_auto_packet_size(cam_, &e);
      failed(e, "packet size", stream_);
      packet = arv_camera_gv_get_packet_size(cam_, &e);
      g_clear_error(&e);
    }
    const size_t payload = arv_camera_get_payload(cam_, &e);
    if (failed(e, "payload size", stream_) || payload < size_t(width_) * size_t(height_)) {
      std::fprintf(stderr, "p02-tx: stream %d: payload %zu bytes is not a %dx%d Mono8 frame\n", stream_, payload,
                   width_, height_);
      return false;
    }
    if (P02_INFO_BYTES + payload > kMaxLength) die("frame of %zu bytes is too large for the DMA", payload);

    // CMA buffers: allocated once; the same camera gives the same payload after a reconnect
    if (mem_.empty() || payload != payload_) {
      if (!mem_.empty()) die("stream %d: payload changed from %zu to %zu bytes", stream_, payload_, payload);
      payload_ = payload;
      mem_.resize(opt_.buffers);
      for (auto& m : mem_) m.alloc(P02_INFO_BYTES + payload_);
    }

    // Normal UDP socket instead of the Aravis packet socket (Aravis 0.8.31, arvgvstream.c).
    // The packet socket takes every packet of every interface of the board from the moment it
    // is created; its filter (address and port of this camera) is set some tens of milliseconds
    // later, and Aravis reads everything that arrived in between as packets of this stream. When
    // the other camera is already streaming, its packets set the "last frame ID" of this stream,
    // and the first frames of this camera (lower IDs) are then discarded as late frames.
    // Measured: 10 or 11 whole frames lost at the start of the second stream, in 3 of 5 starts.
    // The UDP socket only gets the packets for its own port. It costs more CPU: 25 % instead of
    // 8 % of the two cores with both cameras at 30 fps.
    if (!opt_.packet_socket && arv_camera_is_gv_device(cam_)) {
      arv_camera_gv_set_stream_options(cam_, ARV_GV_STREAM_OPTION_PACKET_SOCKET_DISABLED);
    }
    str_ = arv_camera_create_stream(cam_, nullptr, nullptr, &e);
    if (failed(e, "cannot create the stream", stream_) || !str_) return false;
    if (ARV_IS_GV_STREAM(str_)) {
      g_object_set(str_, "socket-buffer", ARV_GV_STREAM_SOCKET_BUFFER_FIXED, "socket-buffer-size",
                   gint(std::min<size_t>(4 * payload_, 16u << 20)), "packet-resend",
                   ARV_GV_STREAM_PACKET_RESEND_ALWAYS, nullptr);
    }
    for (size_t i = 0; i < mem_.size(); ++i) {
      // Aravis writes the image behind the 64 bytes of the frame information block
      ArvBuffer* b = arv_buffer_new_full(payload_, mem_[i].virt + P02_INFO_BYTES, reinterpret_cast<void*>(i), nullptr);
      arv_stream_push_buffer(str_, b);
    }
    tx_.reset();
    arv_camera_start_acquisition(cam_, &e);
    if (failed(e, "acquisition start", stream_)) return false;
    std::printf("p02-tx: stream %d: %s at %s, Mono8 %dx%d @ %.1f fps, exposure %s, gain %s, packet %u bytes, "
                "%.0f Mbit/s, %zu buffers\n", stream_, label.c_str(), opt_.cam[stream_].c_str(), width_, height_, fps,
                expo.c_str(), gain.c_str(), packet, double(payload_) * 8.0 * fps / 1e6, mem_.size());
    std::fflush(stdout);
    return true;
  }

  void close() {
    if (cam_) arv_camera_stop_acquisition(cam_, nullptr);
    if (str_) g_object_unref(str_);
    if (cam_) g_object_unref(cam_);
    str_ = nullptr;
    cam_ = nullptr;
  }

  void update_stream_stats() {
    guint64 completed = 0, failures = 0, under = 0, rs = 0, miss = 0;
    arv_stream_get_statistics(str_, &completed, &failures, &under);
    if (ARV_IS_GV_STREAM(str_)) arv_gv_stream_get_statistics(ARV_GV_STREAM(str_), &rs, &miss);
    underruns = base_underruns_ + under;
    resent    = base_resent_ + rs;
    missing   = base_missing_ + miss;
  }

  uint64_t base_underruns_ = 0, base_resent_ = 0, base_missing_ = 0;

  // Start-up diagnostics (--diag): once a second for the first seconds after the camera was opened,
  // where the loop spent its time and every counter of the Aravis stream.
  void print_diag(double since_open_ms, uint64_t frames, double wait_max, double work_max, double flush_max,
                  double dma_max) {
    std::string info;
    const guint n = arv_stream_get_n_infos(str_);
    for (guint i = 0; i < n; ++i) {
      if (arv_stream_get_info_type(str_, i) != G_TYPE_UINT64) continue;
      const guint64 v = arv_stream_get_info_uint64(str_, i);
      if (v == 0) continue;
      info += " ";
      info += arv_stream_get_info_name(str_, i);
      info += "=" + std::to_string(v);
    }
    std::printf("p02-tx: diag stream %d: +%.1f s, %" PRIu64 " frames; longest wait for a frame %.1f ms, longest work on a "
                "frame %.1f ms (cache flush %.1f ms, DMA %.1f ms); Aravis:%s\n", stream_, since_open_ms / 1000.0,
                frames, wait_max, work_max, flush_max, dma_max, info.c_str());
    std::fflush(stdout);
  }

  void stream_loop() {
    double last_frame = now_ms();
    const double t_open = last_frame;
    double   t_diag = t_open, wait_max = 0, work_max = 0, flush_max = 0, dma_max = 0;
    uint64_t diag_frames = 0;
    while (!g_stop) {
      const double t_wait = now_ms();
      if (opt_.diag && t_wait - t_open < 6000 && t_wait - t_diag >= 1000) {
        print_diag(t_wait - t_open, diag_frames, wait_max, work_max, flush_max, dma_max);
        t_diag   = t_wait;
        wait_max = work_max = flush_max = dma_max = 0;
      }
      ArvBuffer* b = arv_stream_timeout_pop_buffer(str_, 200000);  // 200 ms
      const double t_got = now_ms();
      wait_max = std::max(wait_max, t_got - t_wait);
      if (!b) {
        if (now_ms() - last_frame > 3000) {
          std::fprintf(stderr, "p02-tx: stream %d: no frame for 3 s, opening the camera again\n", stream_);
          break;
        }
        continue;
      }
      last_frame = now_ms();
      const size_t idx = reinterpret_cast<size_t>(arv_buffer_get_user_data(b));
      size_t       bytes = 0;
      arv_buffer_get_data(b, &bytes);
      if (arv_buffer_get_status(b) != ARV_BUFFER_STATUS_SUCCESS
          || arv_buffer_get_payload_type(b) != ARV_BUFFER_PAYLOAD_TYPE_IMAGE
          || arv_buffer_get_image_width(b) != width_ || arv_buffer_get_image_height(b) != height_
          || bytes < size_t(width_) * size_t(height_) || idx >= mem_.size()) {
        ++bad;
        arv_stream_push_buffer(str_, b);
        continue;
      }
      const uint32_t image_bytes = uint32_t(width_) * uint32_t(height_);
      p02_frame_info info{};
      info.magic               = P02_INFO_MAGIC;
      info.version             = P02_INFO_VERSION;
      info.info_bytes          = P02_INFO_BYTES;
      info.payload_bytes       = image_bytes;
      info.pixel_format        = P02_PIXFMT_MONO8;
      info.width               = uint16_t(width_);
      info.height              = uint16_t(height_);
      info.stride              = uint32_t(width_);
      info.camera              = uint32_t(stream_);
      info.frame_number        = number_++;
      info.camera_timestamp_ns = arv_buffer_get_timestamp(b);
      info.camera_frame_id     = arv_buffer_get_frame_id(b);
      info.tx_time_ns          = now_ns();
      std::memcpy(mem_[idx].virt, &info, sizeof info);

      const uint32_t frame_bytes = P02_INFO_BYTES + image_bytes;
      const double   t_flush     = now_ms();
      mem_[idx].to_pl(frame_bytes);  // the image came through the CPU: bring it to DDR for the DMA
      flush_max = std::max(flush_max, now_ms() - t_flush);
      const uint64_t t0 = now_ns();
      tx_.start(mem_[idx].phys, frame_bytes);
      if (int r = tx_.wait(1000, 100)) {
        std::fprintf(stderr, "p02-tx: stream %d: frame-read DMA %s, DMASR 0x%08x\n", stream_,
                     r == 1 ? "timeout" : "error", tx_.sr());
        ++dma_errors;
        tx_.reset();
      } else {
        ++sent;
        dma_us_sum += (now_ns() - t0) / 1000;
      }
      dma_max = std::max(dma_max, double(now_ns() - t0) / 1e6);
      arv_stream_push_buffer(str_, b);
      work_max = std::max(work_max, now_ms() - t_got);
      ++diag_frames;
      update_stream_stats();
      if (opt_.frames && sent >= opt_.frames) break;
    }
    update_stream_stats();
    base_underruns_ = underruns;
    base_resent_    = resent;
    base_missing_   = missing;
    if (opt_.frames && sent >= opt_.frames) g_stop = true;
  }
};

void usage() {
  std::puts("usage: p02-tx [--cam0 <id | IP>] [--cam1 <id | IP>] [--mask 1|2|3] [--fps N]\n"
            "              [--exposure auto|keep|<us>] [--gain auto|keep|<value>] [--packet-size bytes]\n"
            "              [--buffers N] [--frames N] [--stats seconds] [--no-irq-affinity]\n"
            "              [--packet-socket] [--diag]");
}

}  // namespace

int main(int argc, char** argv) {
  Options o;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto val = [&]() -> const char* {
      if (i + 1 >= argc) die("%s needs a value", a.c_str());
      return argv[++i];
    };
    if (a == "--cam0") o.cam[0] = val();
    else if (a == "--cam1") o.cam[1] = val();
    else if (a == "--mask") o.mask = unsigned(std::strtoul(val(), nullptr, 0));
    else if (a == "--fps") o.fps = std::strtod(val(), nullptr);
    else if (a == "--exposure" || a == "--gain") {
      const std::string v = val();
      double x = v == "auto" ? kAuto : v == "keep" ? kKeep : std::strtod(v.c_str(), nullptr);
      if (x != kAuto && x != kKeep && x < 0) die("%s: auto, keep or a value", a.c_str());
      (a == "--exposure" ? o.exposure_us : o.gain) = x;
    }
    else if (a == "--packet-size") o.packet_size = int(std::strtol(val(), nullptr, 0));
    else if (a == "--buffers") o.buffers = unsigned(std::strtoul(val(), nullptr, 0));
    else if (a == "--frames") o.frames = std::strtoull(val(), nullptr, 0);
    else if (a == "--stats") o.stats_s = std::strtod(val(), nullptr);
    else if (a == "--no-irq-affinity") o.irq_affinity = false;
    else if (a == "--diag") o.diag = true;
    else if (a == "--packet-socket") o.packet_socket = true;
    else if (a == "-h" || a == "--help") { usage(); return 0; }
    else { usage(); die("unknown option %s", a.c_str()); }
  }
  if (o.mask < 1 || o.mask > 3) die("--mask: 1, 2 or 3");
  if (o.buffers < 2 || o.buffers > 32) die("--buffers: 2 .. 32");
  if (o.fps <= 0 || o.stats_s <= 0) die("--fps and --stats must be greater than 0");

  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);

  Pl pl;
  pl.open();
  std::printf("p02-tx: node %c, hardware %u.%u.%u, link %s\n", pl.node(), pl.hw_version() >> 16,
              (pl.hw_version() >> 8) & 0xff, pl.hw_version() & 0xff, pl.link_up() ? "UP" : "DOWN");
  for (int s = 0; s < 2; ++s) {
    TxDma t;
    t.r = pl.tx[s];
    t.reset();
  }
  pl.packet_layer_reset();  // frame IDs and counters start at 0

  const long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
  if (o.irq_affinity && ncpu > 1) {
    for (unsigned s = 0; s < 2; ++s) {
      const std::string ifname = "eth" + std::to_string(s);
      const unsigned    cpu    = s % unsigned(ncpu);
      if (set_irq_cpu(ifname.c_str(), cpu)) std::printf("p02-tx: interrupt of %s on CPU %u\n", ifname.c_str(), cpu);
      else std::fprintf(stderr, "p02-tx: cannot move the interrupt of %s\n", ifname.c_str());
    }
  }

  std::vector<std::unique_ptr<CameraTx>> cams;
  std::vector<std::thread>               threads;
  for (int s = 0; s < 2; ++s) {
    if (!(o.mask & (1u << s))) continue;
    cams.emplace_back(new CameraTx(s, o, pl));
    threads.emplace_back([c = cams.back().get()] { c->run(); });
  }

  LinkWatch watch;
  watch.start(pl);
  double   t_down         = pl.link_up() ? -1 : now_ms();
  uint32_t discarded_down = pl.regs.rd(P02_REG_MUX_DISCARDED);

  std::vector<uint64_t> last_sent(cams.size(), 0);
  double t_last = now_ms();
  while (!g_stop) {
    for (int i = 0; i < int(o.stats_s * 10) && !g_stop; ++i) {
      sleep_ms(100);
      LinkWatch::Event ev;
      while (watch.pop(ev)) {
        if (!ev.up) {
          t_down         = ev.t_ms;
          discarded_down = pl.regs.rd(P02_REG_MUX_DISCARDED);
          std::printf("p02-tx: link DOWN (status 0x%03x)\n", ev.status);
        } else if (t_down >= 0) {
          std::printf("p02-tx: link UP after %.0f ms; %u packets were thrown away\n", ev.t_ms - t_down,
                      pl.regs.rd(P02_REG_MUX_DISCARDED) - discarded_down);
        } else {
          std::printf("p02-tx: link UP\n");
        }
        std::fflush(stdout);
      }
    }
    const double now = now_ms(), dt = (now - t_last) / 1000.0;
    t_last = now;
    std::string line;
    char        buf[256];
    for (size_t i = 0; i < cams.size(); ++i) {
      CameraTx&      c = *cams[i];
      const uint64_t n = c.sent;
      std::snprintf(buf, sizeof buf, "cam%d %s %.1f fps sent %" PRIu64 " bad %" PRIu64 " lost-pkt %" PRIu64
                    " resent %" PRIu64 " underrun %" PRIu64 " dma %.1f ms%s | ", c.stream(), c.open_ok ? "ok" : "NO CAMERA",
                    double(n - last_sent[i]) / dt, n, uint64_t(c.bad), uint64_t(c.missing), uint64_t(c.resent),
                    uint64_t(c.underruns), n ? double(c.dma_us_sum) / double(n) / 1000.0 : 0.0,
                    c.dma_errors ? " DMA ERRORS" : "");
      line += buf;
      last_sent[i] = n;
    }
    std::snprintf(buf, sizeof buf, "link %s, thrown away %u packets", pl.link_up() ? "UP" : "DOWN",
                  pl.regs.rd(P02_REG_MUX_DISCARDED));
    line += buf;
    std::puts(line.c_str());
    std::fflush(stdout);
  }
  for (auto& t : threads) t.join();
  for (size_t i = 0; i < cams.size(); ++i) {
    std::printf("p02-tx: cam%d: frames sent %" PRIu64 ", bad %" PRIu64 ", missing packets %" PRIu64 ", resent %" PRIu64
                ", underruns %" PRIu64 ", DMA errors %" PRIu64 ", camera opened again %" PRIu64 " times\n", cams[i]->stream(),
                uint64_t(cams[i]->sent), uint64_t(cams[i]->bad), uint64_t(cams[i]->missing), uint64_t(cams[i]->resent),
                uint64_t(cams[i]->underruns), uint64_t(cams[i]->dma_errors), uint64_t(cams[i]->reopened));
  }
  std::printf("p02-tx: tx stream 0: frames %u, packets %u; tx stream 1: frames %u, packets %u; mux: sent %u, thrown away %u\n",
              pl.regs.rd(P02_REG_TX0_FRAMES), pl.regs.rd(P02_REG_TX0_PACKETS), pl.regs.rd(P02_REG_TX1_FRAMES),
              pl.regs.rd(P02_REG_TX1_PACKETS), pl.regs.rd(P02_REG_MUX_SENT), pl.regs.rd(P02_REG_MUX_DISCARDED));
  return 0;
}
