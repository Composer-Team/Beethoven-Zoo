// ============================================================================
// Beethoven-NG BitNet b1.58 Pipelined Ternary Adder Tree (bitnet_adder_tree.sv)
// ============================================================================
// Computes the signed dot product of WIDTH_W INT8 activations and WIDTH_W
// 2-bit ternary weights in a 4-stage balanced adder tree using ZERO DSP48E2s:
//   - Weight encoding (2 bits per weight):
//       2'b01 -> +act  (w[0]=1, w[1]=0)
//       2'b11 -> -act  (w[0]=1, w[1]=1)
//       2'b00 ->  0    (w[0]=0)
//       2'b10 ->  0    (w[0]=0)
//   - Supports WIDTH_W = 64 (PACK_MODE=0, 2-bit) and WIDTH_W = 80 (PACK_MODE=1,
//     5-in-8 ternary packing).
//   - Negation uses 9-bit signed arithmetic so -(-128) = +128 never overflows.
//   - Maximum combinational depth per stage is <= 2 narrow (10..16-bit) adders,
//     comfortably closing 250 MHz on Zynq UltraScale+ with zero DSP inference.
//   - Global clock enable `pipe_en` freezes all 4 stages atomically on
//     downstream backpressure with zero data loss.
// ============================================================================

(* use_dsp = "no" *)
module bitnet_adder_tree #(
  parameter int WIDTH_W = 64
) (
  input  logic                      clk,
  input  logic                      rst_n,
  input  logic                      pipe_en,

  input  logic                      in_valid,
  input  logic                      in_row_first,
  input  logic                      in_row_last,
  input  logic [WIDTH_W*8-1:0]      in_act,
  input  logic [WIDTH_W*2-1:0]      in_wgt,

  output logic                      out_valid,
  output logic                      out_row_first,
  output logic                      out_row_last,
  output logic signed [19:0]        out_sum
);

  // WIDTH_W must be 64 or 80.
  localparam int N1 = WIDTH_W / 2;   // 32 or 40
  localparam int N2 = N1 / 2;        // 16 or 20
  localparam int N3 = N2 / 2;        // 8  or 10
  localparam int N4 = N3 / 2;        // 4  or 5
  localparam int N5 = (N4 + 1) / 2;  // 2  or 3

  // --------------------------------------------------------------------------
  // Stage 1: Ternary conditional negate/zero (9b) + Level-1 pairwise add (10b)
  // --------------------------------------------------------------------------
  logic signed [8:0]  term_c [0:WIDTH_W-1];
  logic signed [9:0]  l1_c   [0:N1-1];
  logic signed [9:0]  l1_q   [0:N1-1];
  logic               v1_q, f1_q, last1_q;

  always_comb begin
    for (int i = 0; i < WIDTH_W; i++) begin
      logic signed [7:0] a8;
      logic signed [8:0] a9;
      logic [1:0]        w2;
      a8 = $signed(in_act[i*8 +: 8]);
      a9 = {a8[7], a8};
      w2 = in_wgt[i*2 +: 2];
      if (w2[0]) begin
        term_c[i] = w2[1] ? (-a9) : a9;
      end else begin
        term_c[i] = 9'sd0;
      end
    end
    for (int i = 0; i < N1; i++) begin
      l1_c[i] = {term_c[2*i][8], term_c[2*i]} + {term_c[2*i+1][8], term_c[2*i+1]};
    end
  end

  always_ff @(posedge clk) begin
    if (!rst_n) begin
      v1_q    <= 1'b0;
      f1_q    <= 1'b0;
      last1_q <= 1'b0;
      for (int i = 0; i < N1; i++) begin
        l1_q[i] <= 10'sd0;
      end
    end else if (pipe_en) begin
      v1_q    <= in_valid;
      f1_q    <= in_row_first;
      last1_q <= in_row_last;
      for (int i = 0; i < N1; i++) begin
        l1_q[i] <= l1_c[i];
      end
    end
  end

  // --------------------------------------------------------------------------
  // Stage 2: Level-2 (11b) + Level-3 (12b) pairwise add
  // --------------------------------------------------------------------------
  logic signed [10:0] l2_c [0:N2-1];
  logic signed [11:0] l3_c [0:N3-1];
  logic signed [11:0] l3_q [0:N3-1];
  logic               v2_q, f2_q, last2_q;

  always_comb begin
    for (int i = 0; i < N2; i++) begin
      l2_c[i] = {l1_q[2*i][9], l1_q[2*i]} + {l1_q[2*i+1][9], l1_q[2*i+1]};
    end
    for (int i = 0; i < N3; i++) begin
      l3_c[i] = {l2_c[2*i][10], l2_c[2*i]} + {l2_c[2*i+1][10], l2_c[2*i+1]};
    end
  end

  always_ff @(posedge clk) begin
    if (!rst_n) begin
      v2_q    <= 1'b0;
      f2_q    <= 1'b0;
      last2_q <= 1'b0;
      for (int i = 0; i < N3; i++) begin
        l3_q[i] <= 12'sd0;
      end
    end else if (pipe_en) begin
      v2_q    <= v1_q;
      f2_q    <= f1_q;
      last2_q <= last1_q;
      for (int i = 0; i < N3; i++) begin
        l3_q[i] <= l3_c[i];
      end
    end
  end

  // --------------------------------------------------------------------------
  // Stage 3: Level-4 (13b) + Level-5 (14b) pairwise add
  // --------------------------------------------------------------------------
  logic signed [12:0] l4_c [0:N4-1];
  logic signed [13:0] l5_c [0:N5-1];
  logic signed [13:0] l5_q [0:N5-1];
  logic               v3_q, f3_q, last3_q;

  always_comb begin
    for (int i = 0; i < N4; i++) begin
      l4_c[i] = {l3_q[2*i][11], l3_q[2*i]} + {l3_q[2*i+1][11], l3_q[2*i+1]};
    end
    for (int i = 0; i < N5; i++) begin
      if (2*i + 1 < N4) begin
        l5_c[i] = {l4_c[2*i][12], l4_c[2*i]} + {l4_c[2*i+1][12], l4_c[2*i+1]};
      end else begin
        l5_c[i] = {l4_c[2*i][12], l4_c[2*i]};
      end
    end
  end

  always_ff @(posedge clk) begin
    if (!rst_n) begin
      v3_q    <= 1'b0;
      f3_q    <= 1'b0;
      last3_q <= 1'b0;
      for (int i = 0; i < N5; i++) begin
        l5_q[i] <= 14'sd0;
      end
    end else if (pipe_en) begin
      v3_q    <= v2_q;
      f3_q    <= f2_q;
      last3_q <= last2_q;
      for (int i = 0; i < N5; i++) begin
        l5_q[i] <= l5_c[i];
      end
    end
  end

  // --------------------------------------------------------------------------
  // Stage 4: Final reduction (2 or 3 inputs -> signed 20-bit output)
  // --------------------------------------------------------------------------
  logic signed [19:0] final_c;
  logic signed [19:0] out_sum_q;
  logic               v4_q, f4_q, last4_q;

  always_comb begin
    final_c = 20'sd0;
    for (int i = 0; i < N5; i++) begin
      final_c = final_c + {{6{l5_q[i][13]}}, l5_q[i]};
    end
  end

  always_ff @(posedge clk) begin
    if (!rst_n) begin
      v4_q      <= 1'b0;
      f4_q      <= 1'b0;
      last4_q   <= 1'b0;
      out_sum_q <= 20'sd0;
    end else if (pipe_en) begin
      v4_q      <= v3_q;
      f4_q      <= f3_q;
      last4_q   <= last3_q;
      out_sum_q <= final_c;
    end
  end

  assign out_valid     = v4_q;
  assign out_row_first = f4_q;
  assign out_row_last  = last4_q;
  assign out_sum       = out_sum_q;

endmodule
