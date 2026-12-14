#include <beethoven/fpga_handle.h>
#include <beethoven_hardware.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <numeric>
#include <optional>
#include <string>
#include <vector>

using namespace beethoven;

namespace {
constexpr int kInnerDimension = 16;
constexpr int kLargeInnerDimension = 64;
constexpr int kMaxInnerDimension = 512;
constexpr int kMagnitudeMask = (1 << (DATA_WIDTH_BYTES * 8 - 1)) - 1;
constexpr int kSignBit = 1 << (DATA_WIDTH_BYTES * 8 - 1);

int16_t fp_to_fixp(int numerator, int denominator) {
  const int magnitude = (std::abs(numerator) << FRAC_BITS) / denominator;
  return static_cast<int16_t>(magnitude | (numerator < 0 ? kSignBit : 0));
}

double fixp_to_fp(int16_t value) {
  const double magnitude = static_cast<double>(value & kMagnitudeMask) / (1 << FRAC_BITS);
  return (value & kSignBit) ? -magnitude : magnitude;
}

int16_t fixed_product(int16_t lhs, int16_t rhs) {
  const int lhs_magnitude = lhs & kMagnitudeMask;
  const int rhs_magnitude = rhs & kMagnitudeMask;
  const int sign = ((lhs ^ rhs) & kSignBit);
  const int magnitude = ((lhs_magnitude * rhs_magnitude) >> FRAC_BITS) & kMagnitudeMask;
  return static_cast<int16_t>(sign | magnitude);
}

int16_t fixed_add(int16_t lhs, int16_t rhs) {
  const int lhs_mag = lhs & kMagnitudeMask;
  const int rhs_mag = rhs & kMagnitudeMask;
  const int lhs_sign = lhs & kSignBit;
  const int rhs_sign = rhs & kSignBit;

  int mag = 0;
  int sign = 0;
  if (lhs_sign == rhs_sign) {
    mag = lhs_mag + rhs_mag;
    if (mag > kMagnitudeMask) {
      mag = kMagnitudeMask;
    }
    sign = (mag == 0) ? 0 : lhs_sign;
  } else if (lhs_mag >= rhs_mag) {
    mag = lhs_mag - rhs_mag;
    sign = (mag == 0) ? 0 : lhs_sign;
  } else {
    mag = rhs_mag - lhs_mag;
    sign = rhs_sign;
  }
  return static_cast<int16_t>(sign | mag);
}

void fill_matrix(int16_t *host_buf, int inner_dim, int seed) {
  for (int k = 0; k < inner_dim; ++k) {
    for (int i = 0; i < SYSTOLIC_ARRAY_DIM; ++i) {
      host_buf[k * SYSTOLIC_ARRAY_DIM + i] = fp_to_fixp(((seed * k + 2 * i) % 5) + 1, 8);
    }
  }
}

void fill_signed_large_matrices(int16_t *host_act, int16_t *host_wgt, int inner_dim) {
  for (int k = 0; k < inner_dim; ++k) {
    for (int i = 0; i < SYSTOLIC_ARRAY_DIM; ++i) {
      if (i == 0) {
        // Accumulates to +100.0 (exceeds 64.0 threshold that broke 15-bit sign-magnitude add)
        host_act[k * SYSTOLIC_ARRAY_DIM + i] = fp_to_fixp(5, 2);   // +2.5
        host_wgt[k * SYSTOLIC_ARRAY_DIM + i] = fp_to_fixp(5, 2);   // +2.5
      } else if (i == 1) {
        // Accumulates to -100.0 (negative magnitude > 64.0)
        host_act[k * SYSTOLIC_ARRAY_DIM + i] = fp_to_fixp(-5, 2);  // -2.5
        host_wgt[k * SYSTOLIC_ARRAY_DIM + i] = fp_to_fixp(5, 2);   // +2.5
      } else if (i == 2) {
        // Exact alternating cancellation to 0.0
        host_act[k * SYSTOLIC_ARRAY_DIM + i] = fp_to_fixp((k & 1) ? -4 : 4, 1);
        host_wgt[k * SYSTOLIC_ARRAY_DIM + i] = fp_to_fixp(1, 1);
      } else if (i == 3) {
        // Sign crossing from positive through zero to negative
        host_act[k * SYSTOLIC_ARRAY_DIM + i] = fp_to_fixp((k < inner_dim / 2) ? 3 : -5, 2);
        host_wgt[k * SYSTOLIC_ARRAY_DIM + i] = fp_to_fixp(2, 1);
      } else {
        const int a_num = (((k * 3 + i * 5) % 9) - 4);
        const int w_num = (((k * 5 + i * 7) % 9) - 4);
        host_act[k * SYSTOLIC_ARRAY_DIM + i] = fp_to_fixp(a_num, 2);
        host_wgt[k * SYSTOLIC_ARRAY_DIM + i] = fp_to_fixp(w_num, 2);
      }
    }
  }
}

void fill_signed_matrix(int16_t *host_buf, int inner_dim, int seed) {
  for (int k = 0; k < inner_dim; ++k) {
    for (int i = 0; i < SYSTOLIC_ARRAY_DIM; ++i) {
      const int v = ((seed * k + 3 * i + 1) % 11) - 5; // [-5, +5] / 4
      host_buf[k * SYSTOLIC_ARRAY_DIM + i] = fp_to_fixp(v, 4);
    }
  }
}

void compute_expected(const int16_t *host_act,
                      const int16_t *host_wgt,
                      int inner_dim,
                      int16_t *expected) {
  for (int row = 0; row < SYSTOLIC_ARRAY_DIM; ++row) {
    for (int col = 0; col < SYSTOLIC_ARRAY_DIM; ++col) {
      int16_t sum = 0;
      for (int k = 0; k < inner_dim; ++k) {
        const int16_t act = host_act[k * SYSTOLIC_ARRAY_DIM + row];
        const int16_t wgt = host_wgt[k * SYSTOLIC_ARRAY_DIM + col];
        sum = fixed_add(sum, fixed_product(act, wgt));
      }
      expected[col * SYSTOLIC_ARRAY_DIM + row] = sum;
    }
  }
}

int check_outputs(const int16_t *host_out, const int16_t *expected, const char *label) {
  int errors = 0;
  for (int i = 0; i < SYSTOLIC_ARRAY_DIM; ++i) {
    for (int j = 0; j < SYSTOLIC_ARRAY_DIM; ++j) {
      const int index = i * SYSTOLIC_ARRAY_DIM + j;
      if (host_out[index] != expected[index]) {
        if (errors < 16) {
          std::printf("[FAIL %s] out[%d,%d]: got %.6f (0x%04x), expected %.6f (0x%04x)\n",
                      label,
                      i,
                      j,
                      fixp_to_fp(host_out[index]),
                      static_cast<unsigned>(static_cast<uint16_t>(host_out[index])),
                      fixp_to_fp(expected[index]),
                      static_cast<unsigned>(static_cast<uint16_t>(expected[index])));
        }
        ++errors;
      }
    }
  }
  return errors;
}

struct LatencyStats {
  double min_us;
  double median_us;
  double mean_us;
  double max_us;
};

LatencyStats compute_stats(std::vector<double> samples) {
  std::sort(samples.begin(), samples.end());
  const double sum = std::accumulate(samples.begin(), samples.end(), 0.0);
  const double med = (samples.size() % 2 == 1)
                         ? samples[samples.size() / 2]
                         : 0.5 * (samples[samples.size() / 2 - 1] + samples[samples.size() / 2]);
  return {samples.front(), med, sum / static_cast<double>(samples.size()), samples.back()};
}

int run_benchmark(fpga_handle_t &handle,
                  const std::vector<int> &dims,
                  int warmup,
                  int iters,
                  int cores) {
  using clock = std::chrono::steady_clock;

  if (cores < 1 || iters < 1 || warmup < 0) {
    std::printf("[FAIL] invalid bench args: cores=%d iters=%d warmup=%d\n", cores, iters, warmup);
    return 1;
  }

  const size_t mat_bytes = sizeof(int16_t) * SYSTOLIC_ARRAY_DIM * kMaxInnerDimension;
  const size_t out_bytes = sizeof(int16_t) * SYSTOLIC_ARRAY_DIM * SYSTOLIC_ARRAY_DIM;

  // Note: legacy libbeethoven's remote_ptr lacks a move constructor and has a
  // refcount bug on copy-construction, so default-construct and move-assign
  // (which invokes operator=(remote_ptr&&) safely).
  std::vector<remote_ptr> act_bufs(cores);
  std::vector<remote_ptr> wgt_bufs(cores);
  std::vector<remote_ptr> out_bufs(cores);

  std::vector<int16_t *> host_acts(cores, nullptr);
  std::vector<int16_t *> host_wgts(cores, nullptr);
  std::vector<int16_t *> host_outs(cores, nullptr);

  for (int c = 0; c < cores; ++c) {
    act_bufs[c] = handle.malloc(mat_bytes);
    wgt_bufs[c] = handle.malloc(mat_bytes);
    out_bufs[c] = handle.malloc(out_bytes);
    host_acts[c] = static_cast<int16_t *>(act_bufs[c].getHostAddr());
    host_wgts[c] = static_cast<int16_t *>(wgt_bufs[c].getHostAddr());
    host_outs[c] = static_cast<int16_t *>(out_bufs[c].getHostAddr());
  }

  std::printf("BENCH_HEADER K cores iters warmup "
              "reuse_e2e_median_us reuse_e2e_min_us reuse_e2e_mean_us "
              "full_e2e_median_us full_e2e_min_us full_e2e_mean_us "
              "cpu_ref_us status\n");

  int total_errors = 0;

  for (int k : dims) {
    if (k <= 0 || k > kMaxInnerDimension) {
      std::printf("[FAIL] invalid inner dimension K=%d (must be in 1..%d)\n", k, kMaxInnerDimension);
      return 1;
    }

    std::vector<std::array<int16_t, SYSTOLIC_ARRAY_DIM * SYSTOLIC_ARRAY_DIM>> expected(cores);
    for (int c = 0; c < cores; ++c) {
      fill_signed_matrix(host_acts[c], k, 1 + 2 * c);
      fill_signed_matrix(host_wgts[c], k, 2 + 2 * c);
      compute_expected(host_acts[c], host_wgts[c], k, expected[c].data());
    }

    // Time single-core CPU reference (median of 5 runs)
    std::vector<double> cpu_samples;
    cpu_samples.reserve(5);
    std::array<int16_t, SYSTOLIC_ARRAY_DIM * SYSTOLIC_ARRAY_DIM> cpu_tmp = {};
    for (int r = 0; r < 5; ++r) {
      auto tr0 = clock::now();
      compute_expected(host_acts[0], host_wgts[0], k, cpu_tmp.data());
      auto tr1 = clock::now();
      cpu_samples.push_back(std::chrono::duration<double, std::micro>(tr1 - tr0).count());
    }
    const double cpu_ref_us = compute_stats(cpu_samples).median_us;

    int k_errors = 0;

    // --- 1) Weight-reuse matmul e2e: init_weights once, then warmup + timed matmul e2e ---
    for (int c = 0; c < cores; ++c) {
      // ARM64 dc civac rule: flush zeroed output buffer to DRAM before FPGA DMA writes
      std::memset(host_outs[c], 0, out_bytes);
      handle.copy_to_fpga(out_bufs[c]);
      handle.copy_to_fpga(wgt_bufs[c]);
    }
    {
      std::vector<response_handle<bool>> init_handles;
      init_handles.reserve(cores);
      for (int c = 0; c < cores; ++c) {
        init_handles.push_back(SystolicArrayCore::init_weights(static_cast<uint16_t>(c), k, wgt_bufs[c]));
      }
      for (auto &h : init_handles) {
        h.get();
      }
    }

    auto run_reuse_once = [&]() {
      for (int c = 0; c < cores; ++c) {
        handle.copy_to_fpga(act_bufs[c]);
      }
      std::vector<response_handle<bool>> matmul_handles;
      matmul_handles.reserve(cores);
      for (int c = 0; c < cores; ++c) {
        matmul_handles.push_back(
            SystolicArrayCore::matmul(static_cast<uint16_t>(c), act_bufs[c], k, out_bufs[c]));
      }
      for (auto &h : matmul_handles) {
        h.get();
      }
      for (int c = 0; c < cores; ++c) {
        handle.copy_from_fpga(out_bufs[c]);
      }
    };

    for (int w = 0; w < warmup; ++w) {
      run_reuse_once();
    }
    for (int c = 0; c < cores; ++c) {
      char label[64];
      std::snprintf(label, sizeof(label), "bench_reuse_warmup_k%d_c%d", k, c);
      k_errors += check_outputs(host_outs[c], expected[c].data(), label);
    }

    std::vector<double> reuse_samples;
    reuse_samples.reserve(iters);
    for (int it = 0; it < iters; ++it) {
      auto t0 = clock::now();
      run_reuse_once();
      auto t1 = clock::now();
      reuse_samples.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
    }
    for (int c = 0; c < cores; ++c) {
      char label[64];
      std::snprintf(label, sizeof(label), "bench_reuse_k%d_c%d", k, c);
      k_errors += check_outputs(host_outs[c], expected[c].data(), label);
    }

    // --- 2) Full init_weights + matmul e2e ---
    for (int c = 0; c < cores; ++c) {
      std::memset(host_outs[c], 0, out_bytes);
      handle.copy_to_fpga(out_bufs[c]);
    }

    auto run_full_once = [&]() {
      for (int c = 0; c < cores; ++c) {
        handle.copy_to_fpga(wgt_bufs[c]);
        handle.copy_to_fpga(act_bufs[c]);
      }
      std::vector<response_handle<bool>> init_handles;
      init_handles.reserve(cores);
      for (int c = 0; c < cores; ++c) {
        init_handles.push_back(SystolicArrayCore::init_weights(static_cast<uint16_t>(c), k, wgt_bufs[c]));
      }
      for (auto &h : init_handles) {
        h.get();
      }
      std::vector<response_handle<bool>> matmul_handles;
      matmul_handles.reserve(cores);
      for (int c = 0; c < cores; ++c) {
        matmul_handles.push_back(
            SystolicArrayCore::matmul(static_cast<uint16_t>(c), act_bufs[c], k, out_bufs[c]));
      }
      for (auto &h : matmul_handles) {
        h.get();
      }
      for (int c = 0; c < cores; ++c) {
        handle.copy_from_fpga(out_bufs[c]);
      }
    };

    for (int w = 0; w < warmup; ++w) {
      run_full_once();
    }
    for (int c = 0; c < cores; ++c) {
      char label[64];
      std::snprintf(label, sizeof(label), "bench_full_warmup_k%d_c%d", k, c);
      k_errors += check_outputs(host_outs[c], expected[c].data(), label);
    }

    std::vector<double> full_samples;
    full_samples.reserve(iters);
    for (int it = 0; it < iters; ++it) {
      auto t0 = clock::now();
      run_full_once();
      auto t1 = clock::now();
      full_samples.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
    }
    for (int c = 0; c < cores; ++c) {
      char label[64];
      std::snprintf(label, sizeof(label), "bench_full_k%d_c%d", k, c);
      k_errors += check_outputs(host_outs[c], expected[c].data(), label);
    }

    total_errors += k_errors;
    const LatencyStats reuse_st = compute_stats(reuse_samples);
    const LatencyStats full_st = compute_stats(full_samples);
    std::printf("BENCH K=%d cores=%d iters=%d warmup=%d "
                "reuse_e2e_median_us=%.2f reuse_e2e_min_us=%.2f reuse_e2e_mean_us=%.2f "
                "full_e2e_median_us=%.2f full_e2e_min_us=%.2f full_e2e_mean_us=%.2f "
                "cpu_ref_us=%.2f status=%s\n",
                k,
                cores,
                iters,
                warmup,
                reuse_st.median_us,
                reuse_st.min_us,
                reuse_st.mean_us,
                full_st.median_us,
                full_st.min_us,
                full_st.mean_us,
                cpu_ref_us,
                k_errors == 0 ? "PASS" : "FAIL");
  }

  return total_errors == 0 ? 0 : 1;
}
} // namespace

int main(int argc, char **argv) {
  bool bench = false;
  int warmup = 2;
  int iters = 20;
  int cores = 1;
  std::vector<int> dims = {16, 64, 256, 512};

  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--bench") == 0) {
      bench = true;
    } else if (std::strcmp(argv[i], "--warmup") == 0 && i + 1 < argc) {
      warmup = std::atoi(argv[++i]);
    } else if (std::strcmp(argv[i], "--iters") == 0 && i + 1 < argc) {
      iters = std::atoi(argv[++i]);
    } else if (std::strcmp(argv[i], "--cores") == 0 && i + 1 < argc) {
      cores = std::atoi(argv[++i]);
    } else if (std::strcmp(argv[i], "--dims") == 0 && i + 1 < argc) {
      dims.clear();
      std::string s(argv[++i]);
      size_t pos = 0;
      while (pos < s.size()) {
        size_t comma = s.find(',', pos);
        std::string tok = (comma == std::string::npos) ? s.substr(pos) : s.substr(pos, comma - pos);
        if (!tok.empty()) {
          dims.push_back(std::atoi(tok.c_str()));
        }
        if (comma == std::string::npos) {
          break;
        }
        pos = comma + 1;
      }
    } else {
      std::printf("Unknown argument: %s\n", argv[i]);
      return 1;
    }
  }

  fpga_handle_t handle;
  set_fpga_context(&handle);

  static_assert(DATA_WIDTH_BYTES == sizeof(int16_t), "testbench assumes 16-bit fixed-point data");

  if (bench) {
    const int rc = run_benchmark(handle, dims, warmup, iters, cores);
    handle.shutdown();
    return rc;
  }

  auto activations = handle.malloc(sizeof(int16_t) * SYSTOLIC_ARRAY_DIM * kLargeInnerDimension);
  auto activations2 = handle.malloc(sizeof(int16_t) * SYSTOLIC_ARRAY_DIM * kLargeInnerDimension);
  auto weights = handle.malloc(sizeof(int16_t) * SYSTOLIC_ARRAY_DIM * kLargeInnerDimension);
  auto outputs = handle.malloc(sizeof(int16_t) * SYSTOLIC_ARRAY_DIM * SYSTOLIC_ARRAY_DIM);
  auto outputs2 = handle.malloc(sizeof(int16_t) * SYSTOLIC_ARRAY_DIM * SYSTOLIC_ARRAY_DIM);

  auto *host_act = static_cast<int16_t *>(activations.getHostAddr());
  auto *host_act2 = static_cast<int16_t *>(activations2.getHostAddr());
  auto *host_wgt = static_cast<int16_t *>(weights.getHostAddr());
  auto *host_out = static_cast<int16_t *>(outputs.getHostAddr());
  auto *host_out2 = static_cast<int16_t *>(outputs2.getHostAddr());

  int errors = 0;
  int16_t expected[SYSTOLIC_ARRAY_DIM * SYSTOLIC_ARRAY_DIM] = {};
  int16_t expected2[SYSTOLIC_ARRAY_DIM * SYSTOLIC_ARRAY_DIM] = {};

  // 1) Standard positive test with weight reuse (K = 16)
  fill_matrix(host_act, kInnerDimension, 1);
  fill_matrix(host_act2, kInnerDimension, 3);
  fill_matrix(host_wgt, kInnerDimension, 2);
  compute_expected(host_act, host_wgt, kInnerDimension, expected);
  compute_expected(host_act2, host_wgt, kInnerDimension, expected2);

  handle.copy_to_fpga(activations);
  handle.copy_to_fpga(activations2);
  handle.copy_to_fpga(weights);

  SystolicArrayCore::init_weights(0, kInnerDimension, weights).get();
  SystolicArrayCore::matmul(0, activations, kInnerDimension, outputs).get();
  SystolicArrayCore::matmul(0, activations2, kInnerDimension, outputs2).get();

  handle.copy_from_fpga(outputs);
  handle.copy_from_fpga(outputs2);
  errors += check_outputs(host_out, expected, "call1_k16_pos");
  errors += check_outputs(host_out2, expected2, "call2_k16_reuse");

  // 2) Signed + large (>= 64.0 positive & negative, sign flips, zero cancellation) at K = 16
  fill_signed_large_matrices(host_act, host_wgt, kInnerDimension);
  compute_expected(host_act, host_wgt, kInnerDimension, expected);
  handle.copy_to_fpga(activations);
  handle.copy_to_fpga(weights);

  SystolicArrayCore::init_weights(0, kInnerDimension, weights).get();
  SystolicArrayCore::matmul(0, activations, kInnerDimension, outputs).get();

  handle.copy_from_fpga(outputs);
  errors += check_outputs(host_out, expected, "call3_k16_signed_large");

  // 3) Smaller K values reusing loaded weights (K = 7, K = 1, K = 0)
  compute_expected(host_act, host_wgt, 7, expected);
  SystolicArrayCore::matmul(0, activations, 7, outputs).get();
  handle.copy_from_fpga(outputs);
  errors += check_outputs(host_out, expected, "call4_k7_reuse");

  compute_expected(host_act, host_wgt, 1, expected);
  SystolicArrayCore::matmul(0, activations, 1, outputs).get();
  handle.copy_from_fpga(outputs);
  errors += check_outputs(host_out, expected, "call5_k1_reuse");

  std::memset(expected, 0, sizeof(expected));
  // Pre-fill outputs with non-zero sentinel to verify K = 0 overwrites with zeros
  std::memset(host_out, 0x5A, sizeof(int16_t) * SYSTOLIC_ARRAY_DIM * SYSTOLIC_ARRAY_DIM);
  handle.copy_to_fpga(outputs);
  SystolicArrayCore::matmul(0, activations, 0, outputs).get();
  handle.copy_from_fpga(outputs);
  errors += check_outputs(host_out, expected, "call6_k0_zero");

  // 4) Larger inner dimension (K = 64, multi-burst DRAM traffic) + back-to-back pipelined calls
  fill_signed_matrix(host_act, kLargeInnerDimension, 1);
  fill_signed_matrix(host_act2, kLargeInnerDimension, 5);
  fill_signed_matrix(host_wgt, kLargeInnerDimension, 2);
  compute_expected(host_act, host_wgt, kLargeInnerDimension, expected);
  compute_expected(host_act2, host_wgt, kLargeInnerDimension, expected2);

  handle.copy_to_fpga(activations);
  handle.copy_to_fpga(activations2);
  handle.copy_to_fpga(weights);

  SystolicArrayCore::init_weights(0, kLargeInnerDimension, weights).get();
  auto h1 = SystolicArrayCore::matmul(0, activations, kLargeInnerDimension, outputs);
  auto h2 = SystolicArrayCore::matmul(0, activations2, kLargeInnerDimension, outputs2);
  h1.get();
  h2.get();

  handle.copy_from_fpga(outputs);
  handle.copy_from_fpga(outputs2);
  errors += check_outputs(host_out, expected, "call7_k64_signed");
  errors += check_outputs(host_out2, expected2, "call8_k64_pipelined");

  handle.shutdown();

  if (errors == 0) {
    std::printf("[PASS] systolic_array: all 8 cases (K=16 pos/reuse, K=16 signed/large>=64, "
                "K=7, K=1, K=0, K=64 signed+pipelined) matched %dx%d bit-exact.\n",
                SYSTOLIC_ARRAY_DIM,
                SYSTOLIC_ARRAY_DIM);
    return 0;
  }

  std::printf("[FAIL] systolic_array: %d mismatches.\n", errors);
  return 1;
}
