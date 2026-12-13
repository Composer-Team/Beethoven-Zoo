# `BitNet-b158` — Legacy Beethoven Backport of Zero-DSP BitNet b1.58 Ternary GEMV

Apples-to-apples Legacy Beethoven backport wrapping the **exact untouched** compute RTL (`bitnet_unpack.sv`, `bitnet_adder_tree.sv`, `bitnet_gemv_core.sv`, `sha256sum`-verified verbatim against `Beethoven-NG/examples/bitnet_b158/rtl/`) inside a thin Verilog-2001 adapter (`BitNetCore.v`) and `BlackboxBuilderCustom` Scala config (`BitNetConfig.scala`).

## Build & Run

```bash
# Default 1-core 2-bit Verilator simulation (6/6 bit-exact cases):
beethoven build --simulation
beethoven sim --no-build bitnet_tb

# 3-core 5-in-8 base-3 Verilator simulation (6/6 bit-exact cases):
BITNET_NCORES=3 BITNET_PACK_MODE=1 beethoven build --simulation
BITNET_NCORES=3 BITNET_PACK_MODE=1 beethoven sim --no-build bitnet_tb

# Synthesis elaboration for AUP-ZU3 (100 MHz, 1x S_AXI_HPC0_FPD):
BITNET_NCORES=1 BITNET_PACK_MODE=0 sbt 'run --mode synthesis'
BITNET_NCORES=3 BITNET_PACK_MODE=1 sbt 'run --mode synthesis'
```

## Notes on Legacy Beethoven Workarounds Required

1. **Multi-command `BlackboxBuilderCustom` response bug**: Declaring 2 `BeethovenIOInterface` entries (`load_act` and `run_gemv`) causes Chisel last-connect semantics in `AcceleratorCore.scala` to overwrite `cio_resp_valid` with only command 1, silently dropping command 0's ack. `BitNetExecCmd` + `BitNetCore.v` multiplexes `op = 0 (load_act)` and `op = 1 (run_gemv)` over a single command without modifying `bitnet_gemv_core.sv`.
2. **2 MiB per-allocation `MAP_HUGETLB` ceiling**: Legacy Beethoven's Zynq allocator requires `nr_hugepages > 0` and fails with `ENOMEM` on any single `handle.malloc()` larger than 2 MiB; `sw/bitnet_tb.cc` chunks 48 MiB Gate 2 sweeps and multi-MiB model arenas into `<= 2 MiB` slabs.
3. **ARM64 `dc civac` + `remote_ptr` move-ctor workarounds**: `sw/bitnet_tb.cc` pre-cleans output buffers with `copy_to_fpga()` before DMA and pre-sizes `std::vector<remote_ptr>` before move-assignment.
