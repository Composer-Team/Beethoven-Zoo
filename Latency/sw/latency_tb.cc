// latency_tb -- Legacy Beethoven host for the `Latency` benchmark.
//
//   latency_tb                      verify: every core answers delays 0, 1, 7, 250
//   latency_tb --bench [--iters N] [--delays d0,d1,...]
//       rtt:        one core, issue -> wait, repeated (median and p5/p95, in us)
//       throughput: all LATENCY_NCORES cores issued back to back, then all
//                   awaited, repeated (commands per second)
// The same measurement is made by examples/bench_latency in Beethoven-NG.
#include <beethoven/fpga_handle.h>
#include <beethoven_hardware.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace beethoven;
using clk = std::chrono::steady_clock;

namespace {

constexpr int kWarmup = 5;

double us_since(clk::time_point t0) {
  return std::chrono::duration<double, std::micro>(clk::now() - t0).count();
}

double percentile(std::vector<double> v, double p) {
  std::sort(v.begin(), v.end());
  size_t i = static_cast<size_t>(p * (v.size() - 1) + 0.5);
  return v[i];
}

int run_verify() {
  const uint32_t delays[] = {0, 1, 7, 250};
  for (int c = 0; c < LATENCY_NCORES; ++c)
    for (uint32_t d : delays) LatencyCore::wait(c, d).get();
  // All cores in flight at once.
  std::vector<response_handle<bool>> hs;
  for (int c = 0; c < LATENCY_NCORES; ++c) hs.push_back(LatencyCore::wait(c, 100));
  for (auto &h : hs) h.get();
  std::printf("[PASS] latency: %d core(s) answered delays 0/1/7/250 and a concurrent round\n",
              LATENCY_NCORES);
  return 0;
}

int run_bench(int iters, const std::vector<uint32_t> &delays) {
  std::printf("CSV,framework,cores,delay_cycles,iters,rtt_median_us,rtt_p5_us,rtt_p95_us,throughput_cmds_s\n");
  for (uint32_t d : delays) {
    std::vector<double> rtt;
    for (int i = 0; i < kWarmup + iters; ++i) {
      auto t0 = clk::now();
      LatencyCore::wait(0, d).get();
      if (i >= kWarmup) rtt.push_back(us_since(t0));
    }
    for (int i = 0; i < kWarmup; ++i) {
      std::vector<response_handle<bool>> hs;
      for (int c = 0; c < LATENCY_NCORES; ++c) hs.push_back(LatencyCore::wait(c, d));
      for (auto &h : hs) h.get();
    }
    auto t0 = clk::now();
    for (int i = 0; i < iters; ++i) {
      std::vector<response_handle<bool>> hs;
      for (int c = 0; c < LATENCY_NCORES; ++c) hs.push_back(LatencyCore::wait(c, d));
      for (auto &h : hs) h.get();
    }
    double tput = (double)iters * LATENCY_NCORES / (us_since(t0) * 1e-6);
    std::printf("CSV,legacy,%d,%u,%d,%.3f,%.3f,%.3f,%.1f\n", LATENCY_NCORES, d, iters,
                percentile(rtt, 0.5), percentile(rtt, 0.05), percentile(rtt, 0.95), tput);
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
  // 0 = empty round trip; 250/2,500/25,000/250,000 cycles = 1 us/10 us/100 us/1 ms at 250 MHz.
  std::vector<uint32_t> delays = {0, 250, 2500, 25000, 250000};
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--bench") bench = true;
    else if (a == "--iters" && i + 1 < argc) iters = std::atoi(argv[++i]);
    else if (a == "--delays" && i + 1 < argc) delays = parse_list(argv[++i]);
    else {
      std::fprintf(stderr, "usage: latency_tb [--bench] [--iters N] [--delays d0,d1,...]\n");
      return 2;
    }
  }
  fpga_handle_t handle;
  (void)handle;
  return bench ? run_bench(iters, delays) : run_verify();
}
