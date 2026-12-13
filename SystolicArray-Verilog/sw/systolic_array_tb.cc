#include <beethoven/fpga_handle.h>
#include <beethoven_hardware.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace beethoven;

namespace {
constexpr int kInnerDimension = 16;
constexpr int kLargeInnerDimension = 64;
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
} // namespace

int main() {
  fpga_handle_t handle;
  set_fpga_context(&handle);

  static_assert(DATA_WIDTH_BYTES == sizeof(int16_t), "testbench assumes 16-bit fixed-point data");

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
