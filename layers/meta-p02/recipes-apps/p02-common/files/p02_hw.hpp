// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ANADOLOGIC
// Access to the PL of release 0.2 from user space (shared by the tools of both nodes).
//
//   Pl        maps the register blocks through /dev/mem (after a check that the PL is configured
//             and its clocks run: a read from a PL block without clock hangs the CPU)
//   CmaBuffer physically contiguous memory from the CMA dma-buf heap, with its physical address
//   TxDma     AXI DMA MM2S in simple mode: one frame per transfer (dma_tx0 / dma_tx1)
//   RxRing    AXI DMA S2MM in scatter-gather cyclic mode: the PL writes the received frames to a
//             ring of buffers by itself; software only looks which buffers are complete
//   LinkWatch thread that looks at channel_up once a millisecond and keeps the time of every change
//
// The Linux DMA / GPIO drivers are kept off these blocks (layers/meta-p02/.../p02-link.dtsi).
// Register offsets: AMD PG021 (AXI DMA), PG144 (AXI GPIO). Runs as root.
#ifndef P02_HW_HPP
#define P02_HW_HPP

#include <fcntl.h>
#include <linux/dma-heap.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cinttypes>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include "p02_format.h"

namespace p02 {

[[noreturn]] inline void die(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  std::fputs("p02: ", stderr);
  std::vfprintf(stderr, fmt, ap);
  std::fputc('\n', stderr);
  va_end(ap);
  std::exit(1);
}

inline uint64_t now_ns() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return uint64_t(t.tv_sec) * 1000000000ULL + uint64_t(t.tv_nsec);
}
inline double now_ms() { return double(now_ns()) / 1e6; }

inline void sleep_ms(int ms) {
  timespec t{ms / 1000, (ms % 1000) * 1000000L};
  nanosleep(&t, nullptr);
}

// ---------------------------------------------------------------------------------------------
struct Regs {
  volatile uint32_t* r = nullptr;
  void     wr(uint32_t off, uint32_t v) { r[off / 4] = v; }
  uint32_t rd(uint32_t off) const { return r[off / 4]; }
};

// AXI GPIO
enum : uint32_t { GPIO_DATA = 0x00, GPIO2_DATA = 0x08 };

// AXI DMA
enum : uint32_t {
  MM2S_DMACR = 0x00, MM2S_DMASR = 0x04, MM2S_SA = 0x18, MM2S_SA_MSB = 0x1C, MM2S_LENGTH = 0x28,
  S2MM_DMACR = 0x30, S2MM_DMASR = 0x34, S2MM_CURDESC = 0x38, S2MM_CURDESC_MSB = 0x3C,
  S2MM_TAILDESC = 0x40, S2MM_TAILDESC_MSB = 0x44
};
enum : uint32_t { CR_RS = 1u << 0, CR_RESET = 1u << 2, CR_CYCLIC = 1u << 4, CR_IRQ_THRESHOLD_1 = 1u << 16 };
enum : uint32_t {
  SR_HALTED = 1u << 0, SR_IDLE = 1u << 1, SR_INT_ERR = 1u << 4, SR_SLV_ERR = 1u << 5, SR_DEC_ERR = 1u << 6,
  SR_SG_INT_ERR = 1u << 8, SR_SG_SLV_ERR = 1u << 9, SR_SG_DEC_ERR = 1u << 10, SR_IOC = 1u << 12,
  SR_ERR_IRQ = 1u << 14
};
constexpr uint32_t kSrErrors = SR_INT_ERR | SR_SLV_ERR | SR_DEC_ERR | SR_SG_INT_ERR | SR_SG_SLV_ERR | SR_SG_DEC_ERR;
constexpr uint32_t kMaxLength = (1u << 26) - 1;  // c_sg_length_width = 26

// ---------------------------------------------------------------------------------------------
// Cache: the PL reads and writes DDR behind the back of the CPU cache.
inline void cache_clean_invalidate(const void* p, size_t n) {
  uint64_t ctr;
  asm volatile("mrs %0, ctr_el0" : "=r"(ctr));
  const uintptr_t line = uintptr_t(4) << ((ctr >> 16) & 0xf);
  const uintptr_t end  = uintptr_t(p) + n;
  for (uintptr_t a = uintptr_t(p) & ~(line - 1); a < end; a += line) {
    asm volatile("dc civac, %0" : : "r"(a) : "memory");
  }
  asm volatile("dsb sy" : : : "memory");
}

// Physically contiguous, cached buffer from the CMA dma-buf heap (cma= in the kernel command line).
struct CmaBuffer {
  int      fd   = -1;
  uint8_t* virt = nullptr;
  uint64_t phys = 0;
  size_t   size = 0;

  void alloc(size_t bytes, const char* heap = "/dev/dma_heap/reserved") {
    constexpr size_t kPage = 4096;
    size = (bytes + kPage - 1) & ~(kPage - 1);
    const int hfd = ::open(heap, O_RDWR | O_CLOEXEC);
    if (hfd < 0) die("cannot open %s: %s", heap, std::strerror(errno));
    dma_heap_allocation_data a{};
    a.len      = size;
    a.fd_flags = O_RDWR | O_CLOEXEC;
    if (ioctl(hfd, DMA_HEAP_IOCTL_ALLOC, &a) < 0) {
      die("CMA allocation of %zu bytes failed: %s (cma= too small?)", size, std::strerror(errno));
    }
    ::close(hfd);
    fd = int(a.fd);
    void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) die("mmap of the CMA buffer failed: %s", std::strerror(errno));
    virt = static_cast<uint8_t*>(p);
    std::memset(virt, 0, size);
    const int pm = ::open("/proc/self/pagemap", O_RDONLY);
    if (pm < 0) die("cannot open /proc/self/pagemap (run as root)");
    auto pfn = [pm](uintptr_t va) -> uint64_t {
      uint64_t e = 0;
      if (pread(pm, &e, sizeof(e), off_t(va / kPage) * 8) != sizeof(e) || !(e >> 63)) return 0;
      return e & ((1ULL << 55) - 1);
    };
    const uint64_t pfn0 = pfn(uintptr_t(virt));
    for (size_t off = kPage; off < size; off += kPage) {
      if (pfn0 == 0 || pfn(uintptr_t(virt) + off) != pfn0 + off / kPage) die("CMA buffer is not contiguous");
    }
    ::close(pm);
    phys = pfn0 * kPage;
    cache_clean_invalidate(virt, size);
  }
  // CPU has written [0, bytes): bring it to DDR before the PL reads it.
  void to_pl(size_t bytes) { cache_clean_invalidate(virt, bytes); }
  // The PL has written [0, bytes): forget the cached copy before the CPU reads it.
  void from_pl(size_t bytes) { cache_clean_invalidate(virt, bytes); }
};

// ---------------------------------------------------------------------------------------------
struct Pl {
  int  fd = -1;
  Regs ver, ctrl, status, tx[2], rx[2], regs;

  // Refuses to touch the PL when it is not configured or its clocks are stopped. PS clock
  // controller CRL_APB (UG1087): PLx_REF_CTRL bit 24 = CLKACT; pl_clk0 = AXI-Lite of the GPIOs and
  // DMAs, pl_clk2 = data path and p02_regs.
  void check_pl_ready() const {
    if (FILE* f = std::fopen("/sys/class/fpga_manager/fpga0/state", "r")) {
      char state[32] = {};
      const bool ok = std::fgets(state, sizeof state, f) != nullptr;
      std::fclose(f);
      if (ok && std::strncmp(state, "operating", 9) != 0) {
        state[std::strcspn(state, "\n")] = '\0';
        die("PL not configured (fpga_manager state '%s'): is the bitstream in BOOT.BIN?", state);
      }
    }
    void* a = mmap(nullptr, 0x1000, PROT_READ, MAP_SHARED, fd, off_t(0xFF5E0000));
    if (a == MAP_FAILED) die("mmap of CRL_APB failed: %s", std::strerror(errno));
    const volatile uint32_t* crl = static_cast<const volatile uint32_t*>(a);
    const uint32_t pl0 = crl[0xC0 / 4];
    const uint32_t pl2 = crl[0xC8 / 4];
    munmap(a, 0x1000);
    if (!(pl0 & (1u << 24)) || !(pl2 & (1u << 24))) {
      die("PL clock stopped (PL0_REF_CTRL 0x%08x, PL2_REF_CTRL 0x%08x, bit 24 = CLKACT): a Linux "
          "driver bound to a PL node may have disabled it; check p02-link.dtsi", pl0, pl2);
    }
  }

  Regs map(uint64_t base) const {
    void* a = mmap(nullptr, P02_MAP_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, off_t(base));
    if (a == MAP_FAILED) die("mmap 0x%" PRIx64 " failed: %s", base, std::strerror(errno));
    Regs r;
    r.r = static_cast<volatile uint32_t*>(a);
    return r;
  }

  void open() {
    fd = ::open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) die("cannot open /dev/mem (run as root): %s", std::strerror(errno));
    check_pl_ready();
    // The version register is at the same address in every release: look at it before any block
    // that an older bitstream does not have (an access to an unused address stops the kernel).
    ver = map(P02_ADDR_VERSION);
    const uint32_t magic = ver.rd(GPIO_DATA);
    if (magic != P02_MAGIC_NODE_A && magic != P02_MAGIC_NODE_B) {
      die("version_reg magic 0x%08x: not a bitstream of this design", magic);
    }
    const uint32_t v = hw_version();
    if (v < P02_HW_VERSION(0, 2, 0)) {
      die("hardware %u.%u.%u: this tool needs release 0.2.0 or later (BOOT.BIN with the video "
          "transport)", v >> 16, (v >> 8) & 0xff, v & 0xff);
    }
    ctrl   = map(P02_ADDR_LINK_CTRL);
    status = map(P02_ADDR_LINK_STATUS);
    tx[0]  = map(P02_ADDR_DMA_TX0);
    tx[1]  = map(P02_ADDR_DMA_TX1);
    rx[0]  = map(P02_ADDR_DMA_RX0);
    rx[1]  = map(P02_ADDR_DMA_RX1);
    regs   = map(P02_ADDR_REGS);
    if (regs.rd(P02_REG_ID) != P02_REGS_ID_VALUE) {
      die("p02_regs ID 0x%08x, expected 0x%08x", regs.rd(P02_REG_ID), P02_REGS_ID_VALUE);
    }
  }

  uint32_t hw_version() const { return ver.rd(GPIO2_DATA); }
  char     node() const { return ver.rd(GPIO_DATA) == P02_MAGIC_NODE_A ? 'A' : 'B'; }
  uint32_t link() const { return status.rd(GPIO_DATA); }
  bool     link_up() const { return link() & P02_LINK_CHANNEL_UP; }

  // Packetisers, mux, depacketiser and the FIFOs behind it: state, counters and frame IDs to 0.
  // The frame DMAs must be stopped or reset by the caller.
  void packet_layer_reset() {
    regs.wr(P02_REG_CTRL, P02_REGS_CTRL_RESET);
    sleep_ms(2);
    regs.wr(P02_REG_CTRL, 0);
    sleep_ms(2);
  }

  // Aurora 64B/66B (PG074) reset sequence: reset_pb first, then pma_init (GT); release pma_init,
  // then reset_pb. pma_init is held for 1 s so the GT reset covers a slow reference clock start.
  // Returns the time until channel_up in ms, or -1 when the channel is not up after 3 s.
  double link_reset() {
    const uint32_t c = ctrl.rd(GPIO_DATA) & ~P02_CTRL_POWER_DOWN;
    ctrl.wr(GPIO_DATA, c | P02_CTRL_RESET_PB);
    sleep_ms(10);
    ctrl.wr(GPIO_DATA, c | P02_CTRL_RESET_PB | P02_CTRL_PMA_INIT);
    sleep_ms(1000);
    ctrl.wr(GPIO_DATA, c | P02_CTRL_RESET_PB);
    sleep_ms(100);
    ctrl.wr(GPIO_DATA, c & ~(P02_CTRL_RESET_PB | P02_CTRL_PMA_INIT));
    const double t0 = now_ms();
    while (!link_up() && now_ms() - t0 < 3000) sleep_ms(1);
    return link_up() ? now_ms() - t0 : -1.0;
  }
};

// ---------------------------------------------------------------------------------------------
// AXI DMA MM2S, simple mode: one transfer = one frame (TLAST at the end).
struct TxDma {
  Regs r;

  void reset() {
    r.wr(MM2S_DMACR, CR_RESET);
    for (int i = 0; i < 1000 && (r.rd(MM2S_DMACR) & CR_RESET); ++i) sleep_ms(1);
    if (r.rd(MM2S_DMACR) & CR_RESET) die("frame-read DMA does not leave reset");
    r.wr(MM2S_DMACR, CR_RS);
  }
  void start(uint64_t pa, uint32_t bytes) {
    r.wr(MM2S_DMASR, SR_IOC | SR_ERR_IRQ);
    r.wr(MM2S_SA, uint32_t(pa));
    r.wr(MM2S_SA_MSB, uint32_t(pa >> 32));
    r.wr(MM2S_LENGTH, bytes);  // starts the transfer
  }
  // 0 = done, 1 = timeout, 2 = DMA error. sleep_us > 0: sleep between two looks at the status
  // register instead of using a whole CPU core for the wait.
  int wait(double timeout_ms, unsigned sleep_us = 0) const {
    const double t0 = now_ms();
    for (;;) {
      const uint32_t sr = r.rd(MM2S_DMASR);
      if (sr & kSrErrors) return 2;
      if (sr & SR_IOC) return 0;
      if (now_ms() - t0 > timeout_ms) return 1;
      if (sleep_us) usleep(sleep_us);
    }
  }
  uint32_t sr() const { return r.rd(MM2S_DMASR); }
};

// ---------------------------------------------------------------------------------------------
// AXI DMA S2MM, scatter-gather, cyclic: a ring of descriptors, one buffer each. The DMA fills one
// buffer per frame (the depacketiser ends every frame with TLAST) and goes on to the next one
// without software. A completed descriptor has the Cmplt bit and the number of bytes in its status
// word; software clears the status when it has used the buffer.
//
// Overrun: when software reads nothing for a whole turn of the ring, the DMA starts to overwrite
// buffers that were not read, and the order of the buffers no longer is the order of the frames.
// poll() sees this (the buffer it read last is complete again). It then clears every status word
// and goes on with the first buffer that the DMA completes after that; the frames in between are
// lost and the event is counted in `overruns`. (The current-descriptor register of the DMA is not
// used for this: on the board it was one descriptor ahead of the buffer being filled.)
struct RxFrame {
  unsigned                 index   = 0;        // buffer in the ring
  uint8_t*                 data    = nullptr;  // frame, then the trailer
  uint32_t                 bytes   = 0;        // bytes the DMA wrote (frame in whole words + trailer)
  bool                     sof     = false;    // the buffer starts a stream packet
  bool                     eof     = false;    // the buffer ends a stream packet (TLAST)
  uint32_t                 status  = 0;        // descriptor status word
  const p02_frame_trailer* trailer = nullptr;  // null when the transfer has no trailer
};

struct RxRing {
  struct Bd {  // PG021, descriptor with 64-bit addresses: 0x40 bytes, aligned to 0x40
    uint32_t next, next_msb, buf, buf_msb, rsvd0, rsvd1, control, status, app[5], pad[3];
  };
  enum : uint32_t { BD_CMPLT = 1u << 31, BD_DEC_ERR = 1u << 30, BD_SLV_ERR = 1u << 29, BD_INT_ERR = 1u << 28,
                    BD_RXSOF = 1u << 27, BD_RXEOF = 1u << 26, BD_LEN_MASK = (1u << 26) - 1 };

  Regs                   r;
  CmaBuffer              bd_mem;
  std::vector<CmaBuffer> buf;
  Bd*                    bds       = nullptr;
  unsigned               n         = 0;
  unsigned               next      = 0;
  uint32_t               buf_bytes = 0;
  uint64_t               overruns  = 0;   // times the reader was a whole ring behind
  bool                   searching = false;  // after an overrun: look for the next completed buffer

  void stop() {
    r.wr(S2MM_DMACR, CR_RESET);
    for (int i = 0; i < 1000 && (r.rd(S2MM_DMACR) & CR_RESET); ++i) sleep_ms(1);
    if (r.rd(S2MM_DMACR) & CR_RESET) die("frame-write DMA does not leave reset");
  }

  // count buffers of bytes each; bytes must hold the largest frame + the 16-byte trailer.
  void alloc(unsigned count, uint32_t bytes) {
    static_assert(sizeof(Bd) == 64, "AXI DMA descriptor is 64 bytes");
    if (count < 2 || count > 63) die("ring of %u buffers: 2 .. 63", count);
    if (bytes > kMaxLength) die("buffer of %u bytes: the DMA length field has 26 bits", bytes);
    n         = count;
    buf_bytes = (bytes + 4095u) & ~4095u;
    bd_mem.alloc(4096);
    bds = reinterpret_cast<Bd*>(bd_mem.virt);
    buf.resize(n);
    for (auto& b : buf) b.alloc(buf_bytes);
  }

  void start() {
    stop();
    std::memset(bds, 0, 4096);
    for (unsigned i = 0; i < n; ++i) {
      const uint64_t nx = bd_mem.phys + 64ull * ((i + 1) % n);
      bds[i].next     = uint32_t(nx);
      bds[i].next_msb = uint32_t(nx >> 32);
      bds[i].buf      = uint32_t(buf[i].phys);
      bds[i].buf_msb  = uint32_t(buf[i].phys >> 32);
      bds[i].control  = buf_bytes;
      bds[i].status   = 0;
    }
    bd_mem.to_pl(4096);
    next      = 0;
    overruns  = 0;
    searching = false;
    r.wr(S2MM_CURDESC, uint32_t(bd_mem.phys));
    r.wr(S2MM_CURDESC_MSB, uint32_t(bd_mem.phys >> 32));
    r.wr(S2MM_DMACR, CR_IRQ_THRESHOLD_1 | CR_CYCLIC | CR_RS);
    for (int i = 0; i < 100 && (r.rd(S2MM_DMASR) & SR_HALTED); ++i) sleep_ms(1);
    if (r.rd(S2MM_DMASR) & SR_HALTED) die("frame-write DMA does not start, DMASR 0x%08x", r.rd(S2MM_DMASR));
    // Cyclic mode: the tail pointer is a descriptor that is not in the ring, so the DMA never
    // reaches it and never stops. The write to the tail pointer starts the channel.
    const uint64_t tail = bd_mem.phys + 64ull * n;
    r.wr(S2MM_TAILDESC, uint32_t(tail));
    r.wr(S2MM_TAILDESC_MSB, uint32_t(tail >> 32));
  }

  // True when the next buffer of the ring is complete; f describes it. Call release() after use.
  bool poll(RxFrame& f) {
    if (searching) {
      // after an overrun every status word is 0: the first one that is complete again shows where
      // the DMA is
      unsigned i = 0;
      for (; i < n; ++i) {
        cache_clean_invalidate(&bds[i], sizeof(Bd));
        if (bds[i].status & BD_CMPLT) break;
      }
      if (i == n) return false;
      next      = i;
      searching = false;
    }
    Bd* b = &bds[next];
    cache_clean_invalidate(b, sizeof(Bd));
    const uint32_t st = b->status;
    if (!(st & BD_CMPLT)) return false;
    // The buffer read last is cleared by release(). If it is complete again, the DMA has filled
    // the whole ring since then and is overwriting the buffer at `next` right now.
    Bd* prev = &bds[(next + n - 1) % n];
    cache_clean_invalidate(prev, sizeof(Bd));
    if (prev->status & BD_CMPLT) {
      ++overruns;
      for (unsigned i = 0; i < n; ++i) {
        bds[i].status = 0;
        cache_clean_invalidate(&bds[i], sizeof(Bd));
      }
      searching = true;
      return false;
    }
    f.index  = next;
    f.data   = buf[next].virt;
    f.bytes  = st & BD_LEN_MASK;
    f.sof    = st & BD_RXSOF;
    f.eof    = st & BD_RXEOF;
    f.status = st;
    buf[next].from_pl(f.bytes ? f.bytes : 64);
    f.trailer = (f.eof && f.bytes >= P02_TRAILER_BYTES && f.bytes <= buf_bytes)
                    ? reinterpret_cast<const p02_frame_trailer*>(f.data + f.bytes - P02_TRAILER_BYTES)
                    : nullptr;
    return true;
  }
  void release() {
    Bd* b     = &bds[next];
    b->status = 0;
    cache_clean_invalidate(b, sizeof(Bd));  // to DDR at once: the DMA writes this word next time
    next = (next + 1) % n;
  }
  uint32_t sr() const { return r.rd(S2MM_DMASR); }
};

// ---------------------------------------------------------------------------------------------
// Link supervision: a thread reads the link status word once a millisecond and keeps the time
// (CLOCK_MONOTONIC) of every change of channel_up. The program takes the events with pop().
// The status word is an AXI GPIO input: reading it from a second thread is safe.
struct LinkWatch {
  struct Event {
    double   t_ms   = 0;      // when the change was seen (at most about 1 ms after it happened)
    bool     up     = false;  // new state of channel_up
    uint32_t status = 0;      // link status word at that moment
  };

  ~LinkWatch() { stop(); }

  void start(const Pl& pl) {
    status_ = pl.status;
    up_     = pl.link_up();
    quit_   = false;
    thread_ = std::thread([this] { run(); });
  }
  void stop() {
    quit_ = true;
    if (thread_.joinable()) thread_.join();
  }
  bool up() const { return up_; }
  bool pop(Event& e) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (events_.empty()) return false;
    e = events_.front();
    events_.pop_front();
    return true;
  }

 private:
  void run() {
    bool last = up_;
    while (!quit_) {
      const uint32_t st = status_.rd(GPIO_DATA);
      const bool     u  = st & P02_LINK_CHANNEL_UP;
      if (u != last) {
        last = u;
        up_  = u;
        std::lock_guard<std::mutex> lock(mutex_);
        if (events_.size() < 1024) events_.push_back({now_ms(), u, st});
      }
      usleep(1000);
    }
  }

  Regs              status_;
  std::atomic<bool> up_{false}, quit_{false};
  std::thread       thread_;
  std::mutex        mutex_;
  std::deque<Event> events_;
};

}  // namespace p02

#endif  // P02_HW_HPP
