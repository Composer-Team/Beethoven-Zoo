// memcpy_kernel -- framework-neutral compute kernel of the `MemCpy` benchmark
// (after the ISPASS 2025 Composer-Examples MemCpy: op 0 read, 1 write, 2 copy).
//
// Shared byte-for-byte by Legacy Beethoven (Beethoven-Zoo/MemCpy) and
// Beethoven-NG (examples/bench_memcpy). The kernel only moves data beats; the
// per-framework wrapper issues the DMA requests and reports, through
// `wr_committed`, when every write it issued has reached memory.
//
//   op 0 (read):  consume n_beats read beats, fold them into `checksum`
//   op 1 (write): produce n_beats beats of a fixed pattern (below)
//   op 2 (copy):  pass n_beats read beats to the write side, fold into `checksum`
//   op 3:         reserved; completes immediately
//
// Write pattern: 32-bit word k of beat b is b * WORDS + k, so a host can check
// any byte of the destination. `checksum` is the XOR of every 32-bit word of
// every beat moved. `cycles` counts clock cycles from the accepted start to
// `done_valid` (including the wait for `wr_committed` on ops 1 and 2).
//
// Plain Verilog-2001 so both frameworks' toolchains accept it unchanged.
module memcpy_kernel #(
  parameter DATA_BITS = 512
) (
  input                  clk,
  input                  rst,          // synchronous, active high

  input                  start_valid,
  output                 start_ready,
  input  [1:0]           op,
  input  [31:0]          n_beats,

  input                  rd_valid,
  output                 rd_ready,
  input  [DATA_BITS-1:0] rd_data,

  output                 wr_valid,
  input                  wr_ready,
  output [DATA_BITS-1:0] wr_data,
  input                  wr_committed,

  output                 done_valid,
  input                  done_ready,
  output [31:0]          cycles,
  output [31:0]          checksum
);
  localparam WORDS = DATA_BITS / 32;

  localparam S_IDLE   = 2'd0,
             S_MOVE   = 2'd1,
             S_COMMIT = 2'd2,
             S_DONE   = 2'd3;

  reg [1:0]  state;
  reg [1:0]  op_q;
  reg [31:0] remaining;
  reg [31:0] beat_idx;
  reg [31:0] cycle_q;
  reg [31:0] sum_q;

  wire moving    = (state == S_MOVE) && (remaining != 32'd0);
  wire is_read   = (op_q == 2'd0);
  wire is_write  = (op_q == 2'd1);
  wire is_copy   = (op_q == 2'd2);

  // Write-side pattern for op 1.
  reg [DATA_BITS-1:0] pattern;
  integer k;
  always @(*) begin
    for (k = 0; k < WORDS; k = k + 1)
      pattern[32*k +: 32] = beat_idx * WORDS + k;
  end

  // XOR of the 32-bit words of the beat moved this cycle.
  reg [31:0] fold;
  integer j;
  always @(*) begin
    fold = 32'd0;
    for (j = 0; j < WORDS; j = j + 1)
      fold = fold ^ rd_data[32*j +: 32];
  end

  assign rd_ready   = moving && (is_read || (is_copy && wr_ready));
  assign wr_valid   = moving && (is_write || (is_copy && rd_valid));
  assign wr_data    = is_copy ? rd_data : pattern;

  wire beat_fire = (is_read  && rd_valid && rd_ready) ||
                   (is_write && wr_valid && wr_ready) ||
                   (is_copy  && rd_valid && wr_ready && moving);

  assign start_ready = (state == S_IDLE);
  assign done_valid  = (state == S_DONE);
  assign cycles      = cycle_q;
  assign checksum    = sum_q;

  always @(posedge clk) begin
    if (rst) begin
      state     <= S_IDLE;
      op_q      <= 2'd0;
      remaining <= 32'd0;
      beat_idx  <= 32'd0;
      cycle_q   <= 32'd0;
      sum_q     <= 32'd0;
    end else begin
      if (state == S_MOVE || state == S_COMMIT) cycle_q <= cycle_q + 32'd1;
      case (state)
        S_IDLE: if (start_valid) begin
          op_q      <= op;
          remaining <= n_beats;
          beat_idx  <= 32'd0;
          cycle_q   <= 32'd0;
          sum_q     <= 32'd0;
          state     <= (op == 2'd3) ? S_DONE : S_MOVE;
        end
        S_MOVE: begin
          if (beat_fire) begin
            remaining <= remaining - 32'd1;
            beat_idx  <= beat_idx + 32'd1;
            if (!is_write) sum_q <= sum_q ^ fold;
          end
          if (remaining == 32'd0 || (beat_fire && remaining == 32'd1))
            state <= is_read ? S_DONE : S_COMMIT;
        end
        S_COMMIT: if (wr_committed) state <= S_DONE;
        S_DONE:   if (done_ready) state <= S_IDLE;
      endcase
    end
  end
endmodule
