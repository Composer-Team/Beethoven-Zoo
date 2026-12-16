// memcpy_tb -- Legacy Beethoven host for the `MemCpy` benchmark.
//
//   memcpy_tb                       verify ops 0/1/2 on every core at 64 B, 4 KiB, 64 KiB
//   memcpy_tb --bench [--iters N] [--sizes b0,b1,...]
//       kernel:   card-DDR read / write / copy, timed by the kernel's cycle
//                 counter (GB/s at MEMCPY_CLOCK_MHZ) and by the host (us)
//       host DMA: copy_to_fpga (H2C) and copy_from_fpga (C2H), host-timed
// The same measurement is made by examples/bench_memcpy in Beethoven-NG.
#include <beethoven/fpga_handle.h>
#include <beethoven_hardware.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using namespace beethoven;
using clk = std::chrono::steady_clock;

#ifndef MEMCPY_CLOCK_MHZ
#define MEMCPY_CLOCK_MHZ 250.0  // AWS F2 clk_main_a0
#endif

namespace {

constexpr int kWarmup = 5;
constexpr uint32_t kWords = 16;  // 32-bit words per 64-byte beat

double us_since(clk::time_point t0) {
  return std::chrono::duration<double, std::micro>(clk::now() - t0).count();
}

double median(std::vector<double> v) {
  std::sort(v.begin(), v.end());
  return v[v.size() / 2];
}

uint32_t xor_words(const uint32_t *w, size_t n) {
  uint32_t x = 0;
  for (size_t i = 0; i < n; ++i) x ^= w[i];
  return x;
}

bool fail(const char *what, int core, uint32_t bytes) {
  std::printf("[FAIL] memcpy: %s (core %d, %u bytes)\n", what, core, bytes);
  return false;
}

bool verify_one(fpga_handle_t &h, int core, uint32_t bytes, remote_ptr &src, remote_ptr &dst,
                std::mt19937 &rng) {
  const size_t n = bytes / 4;
  auto *s = static_cast<uint32_t *>(src.getHostAddr());
  auto *d = static_cast<uint32_t *>(dst.getHostAddr());
  for (size_t i = 0; i < n; ++i) s[i] = rng();
  h.copy_to_fpga(src);
  const uint32_t want = xor_words(s, n);

  // op 0: read
  auto r = MemCpyCore::memop(core, 0, bytes, 0, src.getFpgaAddr()).get();
  if (r.checksum != want) return fail("read checksum", core, bytes);

  // op 1: write the pattern word k of beat b = b * 16 + k
  std::memset(d, 0xA5, bytes);
  h.copy_to_fpga(dst);
  MemCpyCore::memop(core, dst.getFpgaAddr(), bytes, 1, 0).get();
  h.copy_from_fpga(dst);
  for (size_t i = 0; i < n; ++i)
    if (d[i] != static_cast<uint32_t>(i)) return fail("write pattern", core, bytes);

  // op 2: copy src -> dst
  std::memset(d, 0x5A, bytes);
  h.copy_to_fpga(dst);
  r = MemCpyCore::memop(core, dst.getFpgaAddr(), bytes, 2, src.getFpgaAddr()).get();
  h.copy_from_fpga(dst);
  if (std::memcmp(s, d, bytes) != 0) return fail("copy data", core, bytes);
  if (r.checksum != want) return fail("copy checksum", core, bytes);
  return true;
}

int run_verify(fpga_handle_t &h) {
  const uint32_t sizes[] = {64, 4096, 65536};
  const uint32_t max = 65536;
  std::mt19937 rng(1);
  // Pre-sized: never move a remote_ptr.
  std::vector<remote_ptr> src(MEMCPY_NCORES), dst(MEMCPY_NCORES);
  for (int c = 0; c < MEMCPY_NCORES; ++c) {
    src[c] = h.malloc(max);
    dst[c] = h.malloc(max);
  }
  for (int c = 0; c < MEMCPY_NCORES; ++c)
    for (uint32_t b : sizes)
      if (!verify_one(h, c, b, src[c], dst[c], rng)) return 1;
  std::printf("[PASS] memcpy: %d core(s), ops read/write/copy at 64 B, 4 KiB, 64 KiB bit-exact\n",
              MEMCPY_NCORES);
  return 0;
}

int run_bench(fpga_handle_t &h, int iters, const std::vector<uint32_t> &sizes) {
  const uint32_t max = *std::max_element(sizes.begin(), sizes.end());
  remote_ptr src = h.malloc(max), dst = h.malloc(max);
  std::memset(src.getHostAddr(), 0x3C, max);
  h.copy_to_fpga(src);
  const char *names[] = {"read", "write", "copy"};
  std::printf("CSV,framework,kind,bytes,iters,median_cycles,kernel_gb_s,median_host_us,host_gb_s\n");
  for (uint32_t b : sizes) {
    for (uint8_t op = 0; op < 3; ++op) {
      std::vector<double> cyc, us;
      for (int i = 0; i < kWarmup + iters; ++i) {
        auto t0 = clk::now();
        auto r = MemCpyCore::memop(0, dst.getFpgaAddr(), b, op, src.getFpgaAddr()).get();
        double t = us_since(t0);
        if (i >= kWarmup) { cyc.push_back(r.cycles); us.push_back(t); }
      }
      // copy moves the bytes twice (read + write); report bytes moved per direction.
      double c = median(cyc), u = median(us);
      std::printf("CSV,legacy,%s,%u,%d,%.0f,%.3f,%.3f,%.3f\n", names[op], b, iters, c,
                  b / (c / MEMCPY_CLOCK_MHZ * 1e-6) / 1e9, u, b / (u * 1e-6) / 1e9);
    }
    for (int dir = 0; dir < 2; ++dir) {
      std::vector<double> us;
      remote_ptr part = h.malloc(b);  // kept until exit: never move a remote_ptr
      for (int i = 0; i < kWarmup + iters; ++i) {
        auto t0 = clk::now();
        if (dir == 0) h.copy_to_fpga(part); else h.copy_from_fpga(part);
        if (i >= kWarmup) us.push_back(us_since(t0));
      }
      double u = median(us);
      std::printf("CSV,legacy,%s,%u,%d,,,%.3f,%.3f\n", dir == 0 ? "h2c" : "c2h", b, iters, u,
                  b / (u * 1e-6) / 1e9);
    }
  }
  return 0;
}

std::vector<uint32_t> parse_list(const char *s) {
  std::vector<uint32_t> out;
  for (const char *p = s; *p;) {
    out.push_back(static_cast<uint32_t>(std::strtoul(p, const_cast<char **>(&p), 10)));
    if (*p == ',') ++p;
  }
  return out;
}

}  // namespace

int main(int argc, char **argv) {
  bool bench = false;
  int iters = 30;
  std::vector<uint32_t> sizes = {4096, 65536, 1u << 20, 16u << 20, 64u << 20};
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--bench") bench = true;
    else if (a == "--iters" && i + 1 < argc) iters = std::atoi(argv[++i]);
    else if (a == "--sizes" && i + 1 < argc) sizes = parse_list(argv[++i]);
    else {
      std::fprintf(stderr, "usage: memcpy_tb [--bench] [--iters N] [--sizes b0,b1,...]\n");
      return 2;
    }
  }
  fpga_handle_t handle;
  return bench ? run_bench(handle, iters, sizes) : run_verify(handle);
}
