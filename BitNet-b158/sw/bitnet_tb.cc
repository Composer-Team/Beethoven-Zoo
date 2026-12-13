// ============================================================================
// Legacy Beethoven Backport: BitNet b1.58 Zero-DSP Ternary GEMV Benchmark
// ============================================================================
// Wraps the exact untouched `bitnet_gemv_core.sv` / `bitnet_unpack.sv` /
// `bitnet_adder_tree.sv` (sha256sum-identical to Beethoven-NG) for an
// apples-to-apples head-to-head comparison against Beethoven-NG (E23).
//
// Modes:
//   (default)       Bit-exact GEMV verification (sim & AUP-ZU3 silicon)
//   --empty-rtt     Empty-command (n_rows=0) daemon RTT latency (Gate 1)
//   --bench-bw      48 MiB Gate 2 sustained pure-read bandwidth benchmark
//   --bench-llm     Transformer backbone + lm_head projection benchmark
//                   (TinyStories 8L d=320 ffn=1280 or BitNet-700M 2L d=1536)
// ============================================================================
#include <beethoven/fpga_handle.h>
#include <beethoven_hardware.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace beethoven;

namespace {

constexpr int kPackMode   = BITNET_PACK_MODE;
constexpr int kNCores     = BITNET_NCORES;
constexpr int kWPerBeat   = (kPackMode == 0) ? 64 : 80;
constexpr int kBytesBeat  = 16;

inline uint32_t beats_per_row(uint32_t n_cols) {
  return (n_cols + static_cast<uint32_t>(kWPerBeat) - 1u) /
         static_cast<uint32_t>(kWPerBeat);
}

inline uint32_t act_padded_bytes(uint32_t n_cols) {
  uint32_t act_beats = (n_cols + 15u) / 16u;
  return std::max(64u, act_beats * 16u);
}

inline uint32_t out_padded_bytes(uint32_t n_rows) {
  uint32_t b = ((n_rows * 4u) + 63u) & ~63u;
  return std::max(64u, b);
}

struct XorShift64 {
  uint64_t s;
  explicit XorShift64(uint64_t seed) : s(seed ? seed : 0x9e3779b97f4a7c15ULL) {}
  uint64_t next() {
    uint64_t x = s;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    s = x;
    return x;
  }
  int8_t next_ternary() {
    uint64_t r = next() % 3ULL;
    return static_cast<int8_t>(static_cast<int>(r) - 1); // -1, 0, +1
  }
  int8_t next_i8() {
    return static_cast<int8_t>(static_cast<uint8_t>(next() & 0xFFu));
  }
};

// Pack ternary weights {-1, 0, +1} into 128-bit beats matching bitnet_unpack.sv:
//   PACK_MODE=0 (2-bit): 4 weights/byte, 0->00, +1->01, -1->11 (LSB-first)
//   PACK_MODE=1 (5-in-8): 5 weights/byte, base-3 sum_{k=0..4} (w_k+1)*3^k
void pack_ternary_row(const int8_t *row_w, uint32_t n_cols, uint8_t *dst) {
  uint32_t bpr = beats_per_row(n_cols);
  std::memset(dst, 0, static_cast<size_t>(bpr) * kBytesBeat);
  if (kPackMode == 0) {
    for (uint32_t c = 0; c < n_cols; ++c) {
      int8_t w = row_w[c];
      uint8_t code = (w > 0) ? 1u : ((w < 0) ? 3u : 0u);
      dst[c / 4u] |= static_cast<uint8_t>(code << ((c % 4u) * 2u));
    }
  } else {
    // 5 weights per byte, 80 weights per 16-byte beat; pad tail with 0 (digit=1).
    uint32_t total_slots = bpr * 80u;
    for (uint32_t g = 0; g < total_slots / 5u; ++g) {
      uint32_t val = 0;
      uint32_t p3  = 1;
      for (uint32_t k = 0; k < 5u; ++k) {
        uint32_t c = g * 5u + k;
        int8_t w = (c < n_cols) ? row_w[c] : 0;
        uint32_t d = static_cast<uint32_t>(static_cast<int>(w) + 1); // 0,1,2
        val += d * p3;
        p3 *= 3u;
      }
      dst[g] = static_cast<uint8_t>(val);
    }
  }
}

void ref_gemv(const int8_t *act, const std::vector<int8_t> &w_mat,
              uint32_t n_rows, uint32_t n_cols, std::vector<int32_t> &out) {
  out.assign(n_rows, 0);
  for (uint32_t r = 0; r < n_rows; ++r) {
    int32_t acc = 0;
    const int8_t *row = &w_mat[static_cast<size_t>(r) * n_cols];
    for (uint32_t c = 0; c < n_cols; ++c) {
      acc += static_cast<int32_t>(act[c]) * static_cast<int32_t>(row[c]);
    }
    out[r] = acc;
  }
}

inline response_handle<bool> issue_load_act(uint16_t core_id, uint64_t act_addr, uint32_t n_cols) {
  // Alphabetical arg order from BitNetExecCmd: (core_id, addr_a, addr_b, n_cols, n_rows, op)
  return BitNetCore::exec(core_id, act_addr, 0ULL, n_cols, 0u, 0u);
}

inline response_handle<bool> issue_run_gemv(uint16_t core_id, uint32_t n_cols, uint32_t n_rows,
                                            uint64_t out_addr, uint64_t wgt_addr) {
  return BitNetCore::exec(core_id, wgt_addr, out_addr, n_cols, n_rows, 1u);
}

double now_us() {
  using clk = std::chrono::steady_clock;
  return std::chrono::duration<double, std::micro>(clk::now().time_since_epoch()).count();
}

int run_verify(fpga_handle_t &handle) {
  std::printf("=== Legacy Beethoven BitNet b1.58 Verification (ncores=%d, pack_mode=%d) ===\n",
              kNCores, kPackMode);
  struct Case {
    const char *name;
    uint32_t n_rows;
    uint32_t n_cols;
    bool edge_min_i8;
  };
  const Case cases[] = {
      {"small_16x64",     16,  64,  false},
      {"unaligned_17x80", 17,  80,  false},
      {"edge_neg128",     16,  80,  true},
      {"medium_32x300",   32,  300, false},
      {"reuse_proj_a",    24,  160, false},
      {"reuse_proj_b",    24,  160, false},
  };

  XorShift64 rng(42);
  bool prev_reuse = false;
  std::vector<int8_t> cached_act;

  // Allocate reusable buffers (pre-sized to avoid remote_ptr move-ctor bug!)
  const size_t max_act = 8192;
  const size_t max_wgt = 64 * 128 * 16;
  const size_t max_out = 4096;
  auto act_buf = handle.malloc(max_act);
  auto wgt_buf = handle.malloc(max_wgt);
  std::vector<remote_ptr> out_bufs(static_cast<size_t>(kNCores));
  for (int c = 0; c < kNCores; ++c) {
    out_bufs[c] = handle.malloc(max_out);
  }

  for (const auto &tc : cases) {
    const bool is_reuse_b = (std::strcmp(tc.name, "reuse_proj_b") == 0);
    if (!is_reuse_b) {
      cached_act.assign(tc.n_cols, 0);
      for (uint32_t c = 0; c < tc.n_cols; ++c) {
        cached_act[c] = tc.edge_min_i8 ? static_cast<int8_t>(-128) : rng.next_i8();
      }
      uint32_t ab = act_padded_bytes(tc.n_cols);
      std::memset(act_buf.getHostAddr(), 0, ab);
      std::memcpy(act_buf.getHostAddr(), cached_act.data(), tc.n_cols);
      handle.copy_to_fpga(act_buf);
    }

    std::vector<int8_t> w_mat(static_cast<size_t>(tc.n_rows) * tc.n_cols);
    for (size_t i = 0; i < w_mat.size(); ++i) {
      w_mat[i] = tc.edge_min_i8 ? static_cast<int8_t>(-1) : rng.next_ternary();
    }

    uint32_t bpr = beats_per_row(tc.n_cols);
    size_t row_bytes = static_cast<size_t>(bpr) * kBytesBeat;
    auto *w_host = static_cast<uint8_t *>(wgt_buf.getHostAddr());
    for (uint32_t r = 0; r < tc.n_rows; ++r) {
      pack_ternary_row(&w_mat[static_cast<size_t>(r) * tc.n_cols], tc.n_cols,
                       w_host + static_cast<size_t>(r) * row_bytes);
    }
    handle.copy_to_fpga(wgt_buf);

    std::vector<int32_t> expected;
    ref_gemv(cached_act.data(), w_mat, tc.n_rows, tc.n_cols, expected);

    // Load activations onto all cores (unless reusing from previous projection!)
    if (!is_reuse_b) {
      std::vector<response_handle<bool>> lh;
      lh.reserve(static_cast<size_t>(kNCores));
      for (int c = 0; c < kNCores; ++c) {
        lh.push_back(issue_load_act(static_cast<uint16_t>(c),
                                    act_buf.getFpgaAddr(), tc.n_cols));
      }
      for (auto &h : lh) h.get();
    }

    // Split rows across cores and run concurrently
    uint32_t row_off = 0;
    std::vector<uint32_t> c_off(static_cast<size_t>(kNCores), 0);
    std::vector<uint32_t> c_rows(static_cast<size_t>(kNCores), 0);
    std::vector<response_handle<bool>> rh;
    rh.reserve(static_cast<size_t>(kNCores));
    for (int c = 0; c < kNCores; ++c) {
      uint32_t nr = tc.n_rows / static_cast<uint32_t>(kNCores) +
                    (static_cast<uint32_t>(c) < (tc.n_rows % static_cast<uint32_t>(kNCores)) ? 1u : 0u);
      c_off[c]  = row_off;
      c_rows[c] = nr;
      std::memset(out_bufs[c].getHostAddr(), 0x5A, out_padded_bytes(nr));
      // CRITICAL ARM64 fix: clean dirty CPU writes out of cache before FPGA DMA!
      handle.copy_to_fpga(out_bufs[c]);
      if (nr > 0) {
        uint64_t w_addr = wgt_buf.getFpgaAddr() + static_cast<uint64_t>(row_off) * row_bytes;
        rh.push_back(issue_run_gemv(static_cast<uint16_t>(c),
                                    tc.n_cols, nr,
                                    out_bufs[c].getFpgaAddr(), w_addr));
      }
      row_off += nr;
    }
    for (auto &h : rh) h.get();

    int mismatches = 0;
    for (int c = 0; c < kNCores; ++c) {
      if (c_rows[c] == 0) continue;
      handle.copy_from_fpga(out_bufs[c]);
      const auto *got = static_cast<const int32_t *>(out_bufs[c].getHostAddr());
      for (uint32_t r = 0; r < c_rows[c]; ++r) {
        int32_t exp = expected[c_off[c] + r];
        if (got[r] != exp) {
          if (mismatches < 5) {
            std::printf("  MISMATCH [%s] core=%d row=%u: got=%d exp=%d\n",
                        tc.name, c, c_off[c] + r, got[r], exp);
          }
          ++mismatches;
        }
      }
    }
    if (mismatches > 0) {
      std::printf("FAIL [%s]: %d mismatches\n", tc.name, mismatches);
      return 1;
    }
    std::printf("  PASS [%s]: %ux%u bit-exact (%u MACs)\n",
                tc.name, tc.n_rows, tc.n_cols, tc.n_rows * tc.n_cols);
    prev_reuse = (std::strcmp(tc.name, "reuse_proj_a") == 0);
    (void)prev_reuse;
  }

  std::printf("ALL LEGACY BITNET VERIFICATION CASES PASSED!\n");
  return 0;
}

int run_empty_rtt(fpga_handle_t &handle, int iters) {
  auto dummy = handle.malloc(64);
  // Warmup
  for (int i = 0; i < 10; ++i) {
    issue_run_gemv(0, 64, 0, dummy.getFpgaAddr(), dummy.getFpgaAddr()).get();
  }
  std::vector<double> samples;
  samples.reserve(static_cast<size_t>(iters));
  for (int i = 0; i < iters; ++i) {
    double t0 = now_us();
    issue_run_gemv(0, 64, 0, dummy.getFpgaAddr(), dummy.getFpgaAddr()).get();
    samples.push_back(now_us() - t0);
  }
  std::sort(samples.begin(), samples.end());
  double sum = 0.0;
  for (double x : samples) sum += x;
  double med = samples[samples.size() / 2];
  double p99 = samples[static_cast<size_t>(samples.size() * 0.99)];
  std::printf("=== Legacy Beethoven Gate 1 Empty-Command RTT (ncores=%d, iters=%d) ===\n",
              kNCores, iters);
  std::printf("  min=%.3f us  median=%.3f us  mean=%.3f us  p99=%.3f us\n",
              samples.front(), med, sum / static_cast<double>(samples.size()), p99);
  return 0;
}

int run_bench_bw(fpga_handle_t &handle, size_t mb, uint32_t n_cols, int iters, int arm_threads) {
  const uint32_t bpr = beats_per_row(n_cols);
  const size_t row_bytes = static_cast<size_t>(bpr) * kBytesBeat;
  const size_t target_bytes = mb * 1024ULL * 1024ULL;
  const uint32_t rows_per_core = static_cast<uint32_t>(
      target_bytes / (static_cast<size_t>(kNCores) * row_bytes));
  const uint32_t total_rows = rows_per_core * static_cast<uint32_t>(kNCores);
  const size_t ch_bytes = static_cast<size_t>(rows_per_core) * row_bytes;
  const size_t total_wgt_bytes = ch_bytes * static_cast<size_t>(kNCores);
  const double total_wgt_gb = static_cast<double>(total_wgt_bytes) / 1e9;
  const double total_macs_g =
      (static_cast<double>(total_rows) * static_cast<double>(n_cols)) / 1e9;

  std::printf("=== Legacy Beethoven Gate 2 Bandwidth Benchmark (ncores=%d, pack_mode=%d) ===\n",
              kNCores, kPackMode);
  std::printf("  n_cols=%u beats_per_row=%u rows_per_core=%u total_rows=%u packed_wgt=%.2f MiB\n",
              n_cols, bpr, rows_per_core, total_rows,
              static_cast<double>(total_wgt_bytes) / (1024.0 * 1024.0));

  // Legacy Beethoven's Zynq allocator maps 2 MiB MAP_HUGETLB hugepages and
  // cannot allocate a single physically contiguous buffer > 2 MiB. Chunk the
  // 48 MiB sweep into <= 2 MiB slabs so Legacy can execute the full 48 MiB test.
  constexpr size_t kMaxSlabBytes = 2ULL * 1024ULL * 1024ULL;
  const uint32_t max_rows_per_slab = static_cast<uint32_t>(kMaxSlabBytes / row_bytes);
  const uint32_t n_slabs_per_core =
      (rows_per_core + max_rows_per_slab - 1u) / max_rows_per_slab;

  std::printf("  (Legacy 2 MiB hugepage limit: %u slab(s)/core, <=%u rows/slab)\n",
              n_slabs_per_core, max_rows_per_slab);

  auto act_buf = handle.malloc(act_padded_bytes(n_cols));
  std::memset(act_buf.getHostAddr(), 1, act_padded_bytes(n_cols));
  handle.copy_to_fpga(act_buf);

  const size_t total_slabs = static_cast<size_t>(kNCores) * n_slabs_per_core;
  std::vector<remote_ptr> wgt_slabs(total_slabs);
  std::vector<uint32_t> slab_rows(total_slabs, 0);
  std::vector<remote_ptr> out_bufs(static_cast<size_t>(kNCores));
  for (int c = 0; c < kNCores; ++c) {
    out_bufs[c] = handle.malloc(out_padded_bytes(max_rows_per_slab));
    std::memset(out_bufs[c].getHostAddr(), 0, out_padded_bytes(max_rows_per_slab));
    handle.copy_to_fpga(out_bufs[c]);
    uint32_t rem = rows_per_core;
    for (uint32_t s = 0; s < n_slabs_per_core; ++s) {
      uint32_t sr = std::min(rem, max_rows_per_slab);
      rem -= sr;
      size_t idx = static_cast<size_t>(c) * n_slabs_per_core + s;
      slab_rows[idx] = sr;
      size_t sb = static_cast<size_t>(sr) * row_bytes;
      wgt_slabs[idx] = handle.malloc(sb);
      std::memset(wgt_slabs[idx].getHostAddr(), (kPackMode == 0) ? 0x55 : 0x79, sb);
    }
  }

  // Load activations once
  {
    std::vector<response_handle<bool>> lh;
    for (int c = 0; c < kNCores; ++c) {
      lh.push_back(issue_load_act(static_cast<uint16_t>(c),
                                  act_buf.getFpgaAddr(), n_cols));
    }
    for (auto &h : lh) h.get();
  }

  auto run_once = [&](bool sync_wgt_each_call) {
    for (uint32_t s = 0; s < n_slabs_per_core; ++s) {
      if (sync_wgt_each_call) {
        for (int c = 0; c < kNCores; ++c) {
          handle.copy_to_fpga(wgt_slabs[static_cast<size_t>(c) * n_slabs_per_core + s]);
        }
      }
      std::vector<response_handle<bool>> rh;
      for (int c = 0; c < kNCores; ++c) {
        size_t idx = static_cast<size_t>(c) * n_slabs_per_core + s;
        rh.push_back(issue_run_gemv(static_cast<uint16_t>(c), n_cols, slab_rows[idx],
                                    out_bufs[c].getFpgaAddr(), wgt_slabs[idx].getFpgaAddr()));
      }
      for (auto &h : rh) h.get();
      for (int c = 0; c < kNCores; ++c) handle.copy_from_fpga(out_bufs[c]);
    }
  };

  auto measure = [&](bool sync_wgt_each_call) -> double {
    if (!sync_wgt_each_call) {
      for (size_t i = 0; i < total_slabs; ++i) handle.copy_to_fpga(wgt_slabs[i]);
    }
    run_once(sync_wgt_each_call); // Warmup

    std::vector<double> ms_samples;
    ms_samples.reserve(static_cast<size_t>(iters));
    for (int it = 0; it < iters; ++it) {
      double t0 = now_us();
      run_once(sync_wgt_each_call);
      ms_samples.push_back((now_us() - t0) / 1e3);
    }
    std::sort(ms_samples.begin(), ms_samples.end());
    return ms_samples[ms_samples.size() / 2];
  };

  double med_sync = measure(true);
  double bw_sync  = total_wgt_gb / (med_sync / 1e3);
  double mac_sync = total_macs_g / (med_sync / 1e3);
  std::printf("  [1] copy_to_fpga every call:    median=%.3f ms  eff_BW=%.3f GB/s  (%.2f GMAC/s)\n",
              med_sync, bw_sync, mac_sync);

  double t_s0 = now_us();
  for (size_t i = 0; i < total_slabs; ++i) handle.copy_to_fpga(wgt_slabs[i]);
  double once_ms = (now_us() - t_s0) / 1e3;

  double med_once = measure(false);
  double bw_once  = total_wgt_gb / (med_once / 1e3);
  double mac_once = total_macs_g / (med_once / 1e3);
  std::printf("  [2] pre-synced once (%.2f ms):  median=%.3f ms  eff_BW=%.3f GB/s  (%.2f GMAC/s)  speedup=%.2fx\n",
              once_ms, med_once, bw_once, mac_once, med_sync / med_once);

  if (arm_threads > 0) {
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> sink{0};
    std::vector<std::thread> thr;
    for (int t = 0; t < arm_threads; ++t) {
      thr.emplace_back([&]() {
        constexpr size_t kSz = 16ULL * 1024ULL * 1024ULL;
        std::vector<uint64_t> mem(kSz / 8, 0x123456789ABCDEF0ULL);
        uint64_t acc = 0;
        while (!stop.load(std::memory_order_relaxed)) {
          for (size_t i = 0; i < mem.size(); i += 8) {
            acc += mem[i];
            mem[i] = acc;
          }
        }
        sink.fetch_add(acc, std::memory_order_relaxed);
      });
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    double med_arm = measure(false);
    stop.store(true, std::memory_order_relaxed);
    for (auto &th : thr) th.join();
    double bw_arm  = total_wgt_gb / (med_arm / 1e3);
    double mac_arm = total_macs_g / (med_arm / 1e3);
    std::printf("  [3] pre-synced + %dx ARM DDR4:   median=%.3f ms  eff_BW=%.3f GB/s  (%.2f GMAC/s, %.1f%% of standalone)\n",
                arm_threads, med_arm, bw_arm, mac_arm, 100.0 * bw_arm / bw_once);
  }
  return 0;
}

int run_bench_llm(fpga_handle_t &handle, uint32_t layers, uint32_t d, uint32_t ffn,
                  uint32_t vocab, int tokens) {
  // Per-layer projections matching our BNG Transformer schedule:
  //   Group 1 (shared load_act of dim d): Q(d,d), K(d,d), V(d,d)
  //   Group 2 (load_act of dim d):        O(d,d)
  //   Group 3 (shared load_act of dim d): gate(ffn,d), up(ffn,d)
  //   Group 4 (load_act of dim ffn):      down(d,ffn)
  // Plus final lm_head(vocab, d) with load_act(d).
  // Allocate <= 2 MiB slab arenas so Legacy Beethoven's MAP_HUGETLB allocator
  // can host arbitrary models without hitting its 2 MiB per-alloc ceiling.
  constexpr size_t kArenaCap = 2ULL * 1024ULL * 1024ULL;
  struct Proj {
    uint32_t n_rows;
    uint32_t n_cols;
    bool reload_act;
    size_t arena_idx[4];
    size_t w_off[4];
    uint32_t c_rows[4];
  };

  std::vector<Proj> projs;
  std::vector<size_t> arena_used;
  arena_used.push_back(0);
  size_t total_wgt_bytes = 0;
  auto add_proj = [&](uint32_t nr, uint32_t nc, bool reload) {
    Proj p{};
    p.n_rows = nr;
    p.n_cols = nc;
    p.reload_act = reload;
    uint32_t bpr = beats_per_row(nc);
    size_t rb = static_cast<size_t>(bpr) * kBytesBeat;
    for (int c = 0; c < kNCores; ++c) {
      uint32_t cr = nr / static_cast<uint32_t>(kNCores) +
                    (static_cast<uint32_t>(c) < (nr % static_cast<uint32_t>(kNCores)) ? 1u : 0u);
      p.c_rows[c] = cr;
      size_t sz = std::max<size_t>(64, (static_cast<size_t>(cr) * rb + 63u) & ~size_t(63u));
      if (arena_used.back() + sz > kArenaCap) {
        arena_used.push_back(0);
      }
      p.arena_idx[c] = arena_used.size() - 1;
      p.w_off[c]     = arena_used.back();
      arena_used.back() += sz;
      total_wgt_bytes += sz;
    }
    projs.push_back(p);
  };

  for (uint32_t l = 0; l < layers; ++l) {
    add_proj(d,   d,   true);  // Q
    add_proj(d,   d,   false); // K (reuses Q activation!)
    add_proj(d,   d,   false); // V (reuses Q activation!)
    add_proj(d,   d,   true);  // O
    add_proj(ffn, d,   true);  // gate
    add_proj(ffn, d,   false); // up (reuses gate activation!)
    add_proj(d,   ffn, true);  // down
  }
  const size_t backbone_projs = projs.size();
  const size_t backbone_wgt_bytes = total_wgt_bytes;
  add_proj(vocab, d, true); // lm_head

  std::vector<remote_ptr> wgt_arenas(arena_used.size());
  double t_up0 = now_us();
  for (size_t a = 0; a < arena_used.size(); ++a) {
    wgt_arenas[a] = handle.malloc(arena_used[a]);
    std::memset(wgt_arenas[a].getHostAddr(), (kPackMode == 0) ? 0x55 : 0x79, arena_used[a]);
    handle.copy_to_fpga(wgt_arenas[a]);
  }
  double up_ms = (now_us() - t_up0) / 1e3;

  uint32_t max_dim = std::max({d, ffn, vocab});
  auto act_buf = handle.malloc(act_padded_bytes(max_dim));
  std::memset(act_buf.getHostAddr(), 1, act_padded_bytes(max_dim));
  handle.copy_to_fpga(act_buf);

  std::vector<remote_ptr> out_bufs(static_cast<size_t>(kNCores));
  for (int c = 0; c < kNCores; ++c) {
    out_bufs[c] = handle.malloc(out_padded_bytes(max_dim));
    std::memset(out_bufs[c].getHostAddr(), 0, out_padded_bytes(max_dim));
    handle.copy_to_fpga(out_bufs[c]);
  }

  auto exec_proj = [&](const Proj &p) {
    if (p.reload_act) {
      handle.copy_to_fpga(act_buf);
      std::vector<response_handle<bool>> lh;
      for (int c = 0; c < kNCores; ++c) {
        lh.push_back(issue_load_act(static_cast<uint16_t>(c),
                                    act_buf.getFpgaAddr(), p.n_cols));
      }
      for (auto &h : lh) h.get();
    }
    std::vector<response_handle<bool>> rh;
    for (int c = 0; c < kNCores; ++c) {
      if (p.c_rows[c] == 0) continue;
      rh.push_back(issue_run_gemv(static_cast<uint16_t>(c),
                                  p.n_cols, p.c_rows[c],
                                  out_bufs[c].getFpgaAddr(),
                                  wgt_arenas[p.arena_idx[c]].getFpgaAddr() + p.w_off[c]));
    }
    for (auto &h : rh) h.get();
    for (int c = 0; c < kNCores; ++c) {
      if (p.c_rows[c] > 0) handle.copy_from_fpga(out_bufs[c]);
    }
  };

  // Warmup 1 token
  for (size_t i = 0; i < projs.size(); ++i) exec_proj(projs[i]);

  double backbone_us = 0.0;
  double lmhead_us   = 0.0;
  for (int t = 0; t < tokens; ++t) {
    double t0 = now_us();
    for (size_t i = 0; i < backbone_projs; ++i) exec_proj(projs[i]);
    double t1 = now_us();
    exec_proj(projs[backbone_projs]);
    double t2 = now_us();
    backbone_us += (t1 - t0);
    lmhead_us   += (t2 - t1);
  }

  double bb_ms = (backbone_us / static_cast<double>(tokens)) / 1e3;
  double lm_ms = (lmhead_us   / static_cast<double>(tokens)) / 1e3;
  double bb_toks = 1e3 / bb_ms;
  double bb_bw = (static_cast<double>(backbone_wgt_bytes) / 1e9) / (bb_ms / 1e3);
  double bb_wgt_per_byte = (kPackMode == 0) ? 4.0 : 5.0;

  std::printf("=== Legacy Beethoven BitNet LLM Benchmark (ncores=%d, pack_mode=%d, L=%u, d=%u, ffn=%u, vocab=%u) ===\n",
              kNCores, kPackMode, layers, d, ffn, vocab);
  std::printf("  Pre-synced %.2f MiB weight arena once in %.2f ms (no MMU freeze)\n",
              static_cast<double>(total_wgt_bytes) / (1024.0 * 1024.0), up_ms);
  std::printf("  Backbone ternary (%zu projs, %.2f MiB): %.3f ms/tok  (%.2f tok/s)  eff_BW=%.3f GB/s (%.2f Gwgt/s)\n",
              backbone_projs, static_cast<double>(backbone_wgt_bytes) / (1024.0 * 1024.0),
              bb_ms, bb_toks, bb_bw, bb_bw * bb_wgt_per_byte);
  std::printf("  FPGA lm_head (%ux%u):                 %.3f ms/tok\n", vocab, d, lm_ms);
  return 0;
}

} // namespace

int main(int argc, char **argv) {
  bool do_rtt = false;
  bool do_bw  = false;
  bool do_llm = false;
  size_t mb   = 48;
  uint32_t cols = 4096;
  int iters   = 20;
  int rtt_iters = 1000;
  int arm_threads = 2;
  uint32_t layers = 8;
  uint32_t d = 320;
  uint32_t ffn = 1280;
  uint32_t vocab = 4096;
  int tokens = 16;

  for (int i = 1; i < argc; ++i) {
    std::string a(argv[i]);
    auto eq = a.find('=');
    std::string key = (eq == std::string::npos) ? a : a.substr(0, eq);
    std::string val = (eq == std::string::npos) ? "" : a.substr(eq + 1);
    if (key == "--empty-rtt") {
      do_rtt = true;
    } else if (key == "--bench-bw") {
      do_bw = true;
    } else if (key == "--bench-llm") {
      do_llm = true;
    } else if (key == "--mb") {
      mb = static_cast<size_t>(std::stoull(val));
    } else if (key == "--cols") {
      cols = static_cast<uint32_t>(std::stoul(val));
    } else if (key == "--iters") {
      iters = std::stoi(val);
      rtt_iters = iters;
    } else if (key == "--arm-contention") {
      arm_threads = val.empty() ? 2 : std::stoi(val);
    } else if (key == "--layers") {
      layers = static_cast<uint32_t>(std::stoul(val));
    } else if (key == "--d") {
      d = static_cast<uint32_t>(std::stoul(val));
    } else if (key == "--ffn") {
      ffn = static_cast<uint32_t>(std::stoul(val));
    } else if (key == "--vocab") {
      vocab = static_cast<uint32_t>(std::stoul(val));
    } else if (key == "--tokens") {
      tokens = std::stoi(val);
    }
  }

  fpga_handle_t handle;
  if (do_rtt) return run_empty_rtt(handle, rtt_iters);
  if (do_bw)  return run_bench_bw(handle, mb, cols, iters, arm_threads);
  if (do_llm) return run_bench_llm(handle, layers, d, ffn, vocab, tokens);
  return run_verify(handle);
}
