#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <numeric>
#include <string>
#include <vector>
#include <beethoven/fpga_handle.h>
#include <beethoven_hardware.h>
#include "shake256.hpp"

using namespace beethoven;

// Software reference implementation of SHAKE256 LWR-PRF.
//
// For each vector index v in 0..count-1:
//   1. Absorb (nonce || v) into SHAKE256 (16 bytes total).
//   2. Squeeze N_BLOCKS * 136 bytes.
//   3. For each 136-byte block, extract up to ELEMS_PER_BLK=90 elements
//      of ELEM_WIDTH=12 bits from bits [1079:0] (top 8 bits discarded).
//   4. Accumulate dot product <a, sk> over Z (sk binary).
//   5. Apply LWR rounding to Z_P.
static void shake256_lwr_ref(const uint8_t *nonce_bytes, const uint8_t *sk_bytes,
                              int count, int *prf_out, bool quiet = false)
{
    const int N_LWR = SHAKE256_LWR_N_LWR;     // 445
    const int N = SHAKE256_LWR_N;             // 2048
    const int P = SHAKE256_LWR_P;             // 16
    const int ELEM_WIDTH = 12;                // log2(2*N) = log2(4096)
    const int RATE_BITS = 1088;               // SHAKE256 rate in bits
    const int RATE_BYTES = RATE_BITS / 8;     // 136 bytes per squeeze block
    const int ELEMS_PER_BLK = RATE_BITS / ELEM_WIDTH; // 90 (top 8 bits discarded)
    const int N_BLOCKS = (N_LWR + ELEMS_PER_BLK - 1) / ELEMS_PER_BLK; // 5
    const int OUT_BYTES = N_BLOCKS * RATE_BYTES; // 680

    // Extract binary secret key (bit i = (sk_bytes[i/8] >> (i%8)) & 1)
    int sk[N_LWR];
    for (int i = 0; i < N_LWR; i++)
        sk[i] = (sk_bytes[i / 8] >> (i % 8)) & 1;

    for (int v = 0; v < count; v++) {
        // Input: nonce (8 bytes) || index (8 bytes, little-endian 64-bit)
        Shake256 hasher;
        hasher.update(nonce_bytes, SHAKE256_LWR_NONCE_BYTES);
        uint64_t idx = (uint64_t)v;
        uint8_t idx_bytes[8];
        for (int j = 0; j < 8; j++)
            idx_bytes[j] = (uint8_t)((idx >> (8 * j)) & 0xFF);
        hasher.update(idx_bytes, 8);

        // Squeeze N_BLOCKS full rate blocks
        std::vector<uint8_t> sq = hasher.digest(OUT_BYTES);

        // Extract N_LWR elements, 12 bits each, from successive blocks.
        // Element j within a block = bits [j*12+11 : j*12] of the block byte array.
        // Top 8 bits of each block (bits [1087:1080]) are automatically unused
        // since element 89 ends at bit 1079 (byte 134 bit 7).
        long long dot = 0;
        int elem_count = 0;

        for (int blk = 0; blk < N_BLOCKS && elem_count < N_LWR; blk++) {
            const uint8_t *block = &sq[blk * RATE_BYTES];
            for (int j = 0; j < ELEMS_PER_BLK && elem_count < N_LWR; j++) {
                int bit_start = j * ELEM_WIDTH;
                int byte0 = bit_start / 8;
                int bit0 = bit_start % 8;
                // Read 3 bytes to safely span any 12-bit window
                uint32_t bits = (uint32_t)block[byte0]
                              | ((uint32_t)block[byte0 + 1] << 8)
                              | ((uint32_t)block[byte0 + 2] << 16);
                int elem = (bits >> bit0) & ((1 << ELEM_WIDTH) - 1);
                if (sk[elem_count])
                    dot += elem;
                elem_count++;
            }
        }

        // LWR rounding: floor(P/N * (dot mod N)) mod P
        int inner_mod_2N = (int)(dot & ((2 * N) - 1)); // lower 12 bits
        int msb = (inner_mod_2N >> 11) & 1;            // 1 if in [N, 2N)
        int inner_mod_N = inner_mod_2N & (N - 1);      // lower 11 bits
        int rounded = inner_mod_N >> 7;                 // top 4 bits of 11-bit value
        prf_out[v] = msb ? (P - rounded) & 0xF : rounded;
    }

    if (!quiet)
        printf("Reference generated %d PRF outputs\n", count);
}

static int verify_outputs(const uint8_t *output, const int *expected, int count, bool quiet = false) {
    int out_bytes = count / 2;
    int errors = 0;
    for (int i = 0; i < out_bytes; i++) {
        int hw0 = output[i] & 0xF;
        int hw1 = (output[i] >> 4) & 0xF;
        int idx0 = 2 * i, idx1 = 2 * i + 1;
        if (hw0 != expected[idx0]) {
            if (!quiet && errors < 16)
                printf("PRF[%d] mismatch: hw=%d ref=%d\n", idx0, hw0, expected[idx0]);
            errors++;
        }
        if (hw1 != expected[idx1]) {
            if (!quiet && errors < 16)
                printf("PRF[%d] mismatch: hw=%d ref=%d\n", idx1, hw1, expected[idx1]);
            errors++;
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

static LatencyStats compute_stats(std::vector<double> samples) {
    std::sort(samples.begin(), samples.end());
    double sum = std::accumulate(samples.begin(), samples.end(), 0.0);
    double med = samples.size() % 2 == 1
                     ? samples[samples.size() / 2]
                     : 0.5 * (samples[samples.size() / 2 - 1] + samples[samples.size() / 2]);
    return {samples.front(), med, sum / (double)samples.size(), samples.back()};
}

static int run_benchmark(fpga_handle_t &handle, const std::vector<int> &counts, int warmup, int iters, int cores) {
    using clock = std::chrono::steady_clock;

    std::vector<remote_ptr> nonce_bufs(cores);
    std::vector<remote_ptr> sk_bufs(cores);
    std::vector<remote_ptr> out_bufs(cores);
    std::vector<uint8_t *> nonce_hosts(cores);
    std::vector<uint8_t *> sk_hosts(cores);
    std::vector<uint8_t *> out_hosts(cores);

    for (int c = 0; c < cores; c++) {
        nonce_bufs[c] = handle.malloc(SHAKE256_LWR_NONCE_BYTES);
        sk_bufs[c] = handle.malloc(SHAKE256_LWR_SK_BYTES);
        out_bufs[c] = handle.malloc(SHAKE256_LWR_MAX_COUNT / 2);

        nonce_hosts[c] = (uint8_t *)nonce_bufs[c].getHostAddr();
        sk_hosts[c] = (uint8_t *)sk_bufs[c].getHostAddr();
        out_hosts[c] = (uint8_t *)out_bufs[c].getHostAddr();

        for (int i = 0; i < SHAKE256_LWR_NONCE_BYTES; i++)
            nonce_hosts[c][i] = (uint8_t)(i + 1 + c * 17);
        for (int i = 0; i < SHAKE256_LWR_SK_BYTES; i++)
            sk_hosts[c][i] = (uint8_t)(0x55 ^ (c * 0x13));
    }

    printf("BENCH_HEADER count cores iters warmup e2e_median_us e2e_min_us e2e_mean_us e2e_max_us cmd_median_us cmd_min_us cpu_ref_us status\n");
    int total_errors = 0;

    for (int count : counts) {
        if (count <= 0 || (count % 2) != 0 || count > SHAKE256_LWR_MAX_COUNT) {
            printf("Invalid count %d (must be even and <= %d)\n", count, SHAKE256_LWR_MAX_COUNT);
            return 1;
        }
        std::vector<std::vector<int>> expected(cores, std::vector<int>(count));
        auto t_ref0 = clock::now();
        for (int c = 0; c < cores; c++) {
            shake256_lwr_ref(nonce_hosts[c], sk_hosts[c], count, expected[c].data(), true);
        }
        auto t_ref1 = clock::now();
        double cpu_ref_us = std::chrono::duration<double, std::micro>(t_ref1 - t_ref0).count();

        auto launch_and_wait = [&]() {
            std::vector<response_handle<bool>> handles;
            handles.reserve(cores);
            for (int c = 0; c < cores; c++) {
                handles.push_back(SHAKE256LWRCore::shake256_lwr(
                    static_cast<uint16_t>(c),
                    count,
                    nonce_bufs[c].getFpgaAddr(),
                    out_bufs[c].getFpgaAddr(),
                    sk_bufs[c].getFpgaAddr()
                ));
            }
            for (auto &h : handles) h.get();
        };

        // Warmup + correctness check
        for (int w = 0; w < warmup; w++) {
            for (int c = 0; c < cores; c++) {
                std::memset(out_hosts[c], 0, count / 2);
                handle.copy_to_fpga(out_bufs[c]);
                handle.copy_to_fpga(nonce_bufs[c]);
                handle.copy_to_fpga(sk_bufs[c]);
            }
            launch_and_wait();
            for (int c = 0; c < cores; c++) handle.copy_from_fpga(out_bufs[c]);
        }
        int errors = 0;
        for (int c = 0; c < cores; c++) {
            errors += verify_outputs(out_hosts[c], expected[c].data(), count);
        }
        total_errors += errors;

        // End-to-end timed iterations (copy_to_fpga + submit/wait + copy_from_fpga)
        std::vector<double> e2e_samples;
        e2e_samples.reserve(iters);
        for (int it = 0; it < iters; it++) {
            auto t0 = clock::now();
            for (int c = 0; c < cores; c++) {
                handle.copy_to_fpga(nonce_bufs[c]);
                handle.copy_to_fpga(sk_bufs[c]);
            }
            launch_and_wait();
            for (int c = 0; c < cores; c++) handle.copy_from_fpga(out_bufs[c]);
            auto t1 = clock::now();
            e2e_samples.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
        }
        for (int c = 0; c < cores; c++) {
            errors += verify_outputs(out_hosts[c], expected[c].data(), count);
        }
        total_errors += errors;

        // Command-only timed iterations (submit/wait only, inputs already synced)
        for (int c = 0; c < cores; c++) {
            handle.copy_to_fpga(nonce_bufs[c]);
            handle.copy_to_fpga(sk_bufs[c]);
        }
        std::vector<double> cmd_samples;
        cmd_samples.reserve(iters);
        for (int it = 0; it < iters; it++) {
            auto t0 = clock::now();
            launch_and_wait();
            auto t1 = clock::now();
            cmd_samples.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
        }
        for (int c = 0; c < cores; c++) handle.copy_from_fpga(out_bufs[c]);
        for (int c = 0; c < cores; c++) {
            errors += verify_outputs(out_hosts[c], expected[c].data(), count);
        }
        total_errors += errors;

        LatencyStats e2e = compute_stats(e2e_samples);
        LatencyStats cmd = compute_stats(cmd_samples);
        printf("BENCH count=%d cores=%d iters=%d warmup=%d e2e_median_us=%.2f e2e_min_us=%.2f e2e_mean_us=%.2f e2e_max_us=%.2f cmd_median_us=%.2f cmd_min_us=%.2f cpu_ref_us=%.2f status=%s\n",
               count, cores, iters, warmup,
               e2e.median_us, e2e.min_us, e2e.mean_us, e2e.max_us,
               cmd.median_us, cmd.min_us, cpu_ref_us,
               errors == 0 ? "PASS" : "FAIL");
    }

    return total_errors == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    bool bench = false;
    int iters = 20;
    int warmup = 2;
    int cores = 1;
    std::vector<int> counts = {16, 64, 256, 1024};

    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "--bench") == 0) {
            bench = true;
        } else if (std::strcmp(argv[i], "--iters") == 0 && i + 1 < argc) {
            iters = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--warmup") == 0 && i + 1 < argc) {
            warmup = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--cores") == 0 && i + 1 < argc) {
            cores = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--counts") == 0 && i + 1 < argc) {
            counts.clear();
            std::string s(argv[++i]);
            size_t pos = 0;
            while (pos < s.size()) {
                size_t comma = s.find(',', pos);
                std::string tok = (comma == std::string::npos) ? s.substr(pos) : s.substr(pos, comma - pos);
                if (!tok.empty()) counts.push_back(std::atoi(tok.c_str()));
                if (comma == std::string::npos) break;
                pos = comma + 1;
            }
        }
    }

    fpga_handle_t handle;

    if (bench) {
        return run_benchmark(handle, counts, warmup, iters, cores);
    }

    const int count = 16; // must be even
    const int out_bytes = count / 2; // 2 nibbles packed per byte

    auto nonce_buf = handle.malloc(SHAKE256_LWR_NONCE_BYTES);
    auto sk_buf = handle.malloc(SHAKE256_LWR_SK_BYTES);
    auto out_buf = handle.malloc(out_bytes);

    auto nonce_host = (uint8_t *)nonce_buf.getHostAddr();
    auto sk_host = (uint8_t *)sk_buf.getHostAddr();

    // Test vector
    for (int i = 0; i < SHAKE256_LWR_NONCE_BYTES; i++) nonce_host[i] = (uint8_t)(i + 1);
    for (int i = 0; i < SHAKE256_LWR_SK_BYTES; i++) sk_host[i] = 0x55; // 0b01010101

    // Compute expected PRF outputs using software reference
    int expected[count];
    shake256_lwr_ref(nonce_host, sk_host, count, expected);

    handle.copy_to_fpga(nonce_buf);
    handle.copy_to_fpga(sk_buf);
    printf("Addresses copied\n");

    SHAKE256LWRCore::shake256_lwr(0,
        count,
        nonce_buf.getFpgaAddr(),
        out_buf.getFpgaAddr(),
        sk_buf.getFpgaAddr()
    ).get();

    handle.copy_from_fpga(out_buf);

    // Verify: unpack 4-bit nibbles (lower nibble = first PRF output)
    auto output = (uint8_t *)out_buf.getHostAddr();
    int errors = verify_outputs(output, expected, count);

    if (errors == 0)
        printf("OK: all %d PRF outputs match\n", count);
    else
        printf("FAIL: %d / %d PRF outputs incorrect\n", errors, count);

    return errors > 0 ? 1 : 0;
}
