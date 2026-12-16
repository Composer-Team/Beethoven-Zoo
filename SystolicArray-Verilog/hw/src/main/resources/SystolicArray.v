// Output-stationary systolic array
module SystolicArray #(
  parameter SYSTOLIC_ARRAY_DIM = 8,
  parameter DATA_WIDTH_BITS = 16,
  parameter INT_BITS = 7,
  parameter FRAC_BITS = 8
) (
  input clk,
  input rst,

  input [(SYSTOLIC_ARRAY_DIM * DATA_WIDTH_BITS - 1):0] act_in,
  input act_valid,
  output act_ready,
  input [(SYSTOLIC_ARRAY_DIM * DATA_WIDTH_BITS - 1):0] wgt_in,
  input wgt_valid,
  output wgt_ready,

  output [(SYSTOLIC_ARRAY_DIM * DATA_WIDTH_BITS - 1):0] accumulator_out,
  output accumulator_out_valid,
  input accumulator_out_ready,

  input ctrl_start_matmul,
  output ctrl_start_ready,
  input [19:0] ctrl_inner_dimension
);

// Split the wide buses into per-element lanes across the systolic mesh
wire [(DATA_WIDTH_BITS - 1):0] wgt_shifts   [0:SYSTOLIC_ARRAY_DIM]     [0:(SYSTOLIC_ARRAY_DIM-1)];
wire [(DATA_WIDTH_BITS - 1):0] act_shifts   [0:(SYSTOLIC_ARRAY_DIM-1)] [0:SYSTOLIC_ARRAY_DIM];
wire [(DATA_WIDTH_BITS - 1):0] out_shifts   [0:(SYSTOLIC_ARRAY_DIM-1)] [0:SYSTOLIC_ARRAY_DIM];
wire                           wgt_v_shifts [0:SYSTOLIC_ARRAY_DIM]     [0:(SYSTOLIC_ARRAY_DIM-1)];
wire                           act_v_shifts [0:(SYSTOLIC_ARRAY_DIM-1)] [0:SYSTOLIC_ARRAY_DIM];

// State machine (localparam so names never collide across compilation units)
localparam [1:0]
  ST_IDLE  = 2'd0,
  ST_GO    = 2'd1,
  ST_DRAIN = 2'd2,
  ST_SHIFT = 2'd3;

// One more step than the 2*DIM wavefront length, because the last beat enters
// the mesh one cycle after it is accepted (input register `slot_*` below).
localparam [19:0] DRAIN_CYCLES = 2 * SYSTOLIC_ARRAY_DIM + 1;
localparam [19:0] SHIFT_CYCLES = SYSTOLIC_ARRAY_DIM;

reg [1:0]  state;
reg [19:0] inner_dimension_ctr;

wire [19:0] n_inner_dimension_ctr = inner_dimension_ctr - 20'd1;

// Only consume activation and weight beats simultaneously while in ST_GO.
// An accepted beat is first captured in the input register `slot_*` and enters
// the mesh one cycle later, so the mesh never sees the external valid/data
// signals combinationally: the path from the producer (e.g. a FIFO read port)
// ends at a register, and the path through the multiply-accumulate of the first
// PE starts at one.
// Global step_en freezes both skew shift registers and all PEs on input bubbles,
// preserving exact systolic wavefront alignment, and shifts zeros during ST_DRAIN.
wire go_fire      = (state == ST_GO) && act_valid && wgt_valid;
reg                                                slot_valid;
reg [(SYSTOLIC_ARRAY_DIM * DATA_WIDTH_BITS - 1):0] slot_act;
reg [(SYSTOLIC_ARRAY_DIM * DATA_WIDTH_BITS - 1):0] slot_wgt;
wire step_en      = slot_valid || (state == ST_DRAIN);
wire shift_out_en = (state == ST_SHIFT) && accumulator_out_ready;
wire sr_rst       = rst || ctrl_start_matmul;

assign accumulator_out_valid = (state == ST_SHIFT);
assign ctrl_start_ready      = (state == ST_IDLE);
assign wgt_ready             = go_fire;
assign act_ready             = go_fire;

always @(posedge clk) begin
  if (sr_rst) begin
    slot_valid <= 1'b0;
    slot_act   <= {(SYSTOLIC_ARRAY_DIM * DATA_WIDTH_BITS){1'b0}};
    slot_wgt   <= {(SYSTOLIC_ARRAY_DIM * DATA_WIDTH_BITS){1'b0}};
  end else begin
    slot_valid <= go_fire;
    slot_act   <= go_fire ? act_in : {(SYSTOLIC_ARRAY_DIM * DATA_WIDTH_BITS){1'b0}};
    slot_wgt   <= go_fire ? wgt_in : {(SYSTOLIC_ARRAY_DIM * DATA_WIDTH_BITS){1'b0}};
  end
end

always @(posedge clk) begin
  if (rst) begin
    state               <= ST_IDLE;
    inner_dimension_ctr <= 20'd0;
  end else begin
    case (state)
      ST_IDLE: begin
        if (ctrl_start_matmul) begin
          if (ctrl_inner_dimension == 20'd0) begin
            inner_dimension_ctr <= SHIFT_CYCLES;
            state               <= ST_SHIFT;
          end else begin
            inner_dimension_ctr <= ctrl_inner_dimension;
            state               <= ST_GO;
          end
        end
      end

      ST_GO: begin
        if (go_fire) begin
          if (n_inner_dimension_ctr == 20'd0) begin
            inner_dimension_ctr <= DRAIN_CYCLES;
            state               <= ST_DRAIN;
          end else begin
            inner_dimension_ctr <= n_inner_dimension_ctr;
          end
        end
      end

      ST_DRAIN: begin
        if (n_inner_dimension_ctr == 20'd0) begin
          inner_dimension_ctr <= SHIFT_CYCLES;
          state               <= ST_SHIFT;
        end else begin
          inner_dimension_ctr <= n_inner_dimension_ctr;
        end
      end

      ST_SHIFT: begin
        if (accumulator_out_ready) begin
          if (n_inner_dimension_ctr == 20'd0) begin
            inner_dimension_ctr <= 20'd0;
            state               <= ST_IDLE;
          end else begin
            inner_dimension_ctr <= n_inner_dimension_ctr;
          end
        end
      end

      default: begin
        state               <= ST_IDLE;
        inner_dimension_ctr <= 20'd0;
      end
    endcase
  end
end

generate
  genvar i, j;
  for (i = 0; i < SYSTOLIC_ARRAY_DIM; i = i + 1) begin : gen_row
    // Already zero when no beat was accepted (see the input register above).
    wire [(DATA_WIDTH_BITS - 1):0] wgt_feed = slot_wgt[((i + 1) * DATA_WIDTH_BITS) - 1 -: DATA_WIDTH_BITS];
    wire [(DATA_WIDTH_BITS - 1):0] act_feed = slot_act[((i + 1) * DATA_WIDTH_BITS) - 1 -: DATA_WIDTH_BITS];
    wire                           in_valid = slot_valid;

    assign accumulator_out[(i + 1) * DATA_WIDTH_BITS - 1 -: DATA_WIDTH_BITS] = out_shifts[i][0];
    assign out_shifts[i][SYSTOLIC_ARRAY_DIM] = {DATA_WIDTH_BITS{1'b0}};

    if (i == 0) begin : gen_wgt_direct
      assign wgt_shifts[0][i]   = wgt_feed;
      assign wgt_v_shifts[0][i] = in_valid;
    end else begin : gen_wgt_skew
      ShiftReg #(.WIDTH(DATA_WIDTH_BITS + 1), .DEPTH(i)) sr_wgt (
        .clk   (clk),
        .rst   (sr_rst),
        .en    (step_en),
        .d_in  ({in_valid, wgt_feed}),
        .d_out ({wgt_v_shifts[0][i], wgt_shifts[0][i]})
      );
    end

    if (i == 0) begin : gen_act_direct
      assign act_shifts[i][0]   = act_feed;
      assign act_v_shifts[i][0] = in_valid;
    end else begin : gen_act_skew
      ShiftReg #(.WIDTH(DATA_WIDTH_BITS + 1), .DEPTH(i)) sr_act (
        .clk   (clk),
        .rst   (sr_rst),
        .en    (step_en),
        .d_in  ({in_valid, act_feed}),
        .d_out ({act_v_shifts[i][0], act_shifts[i][0]})
      );
    end

    for (j = 0; j < SYSTOLIC_ARRAY_DIM; j = j + 1) begin : gen_col
      ProcessingElement #(
        .DATA_WIDTH_BITS(DATA_WIDTH_BITS),
        .FRAC_BITS(FRAC_BITS),
        .INT_BITS(INT_BITS)
      ) pe (
        .clk               (clk),
        .rst               (rst),

        .wgt               (wgt_shifts[i][j]),
        .wgt_valid         (wgt_v_shifts[i][j]),

        .act               (act_shifts[i][j]),
        .act_valid         (act_v_shifts[i][j]),

        .accumulator       (out_shifts[i][j]),
        .accumulator_shift (out_shifts[i][j + 1]),
        .shift_out         (shift_out_en),
        .step_en           (step_en),

        .rst_output        (ctrl_start_matmul),

        .wgt_out           (wgt_shifts[i + 1][j]),
        .wgt_valid_out     (wgt_v_shifts[i + 1][j]),
        .act_out           (act_shifts[i][j + 1]),
        .act_valid_out     (act_v_shifts[i][j + 1])
      );
    end
  end
endgenerate

endmodule
