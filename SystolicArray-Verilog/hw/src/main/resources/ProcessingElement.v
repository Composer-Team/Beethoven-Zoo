module ProcessingElement #(
  parameter DATA_WIDTH_BITS = 16,
  parameter INT_BITS = 7,
  parameter FRAC_BITS = 8
)(
  input clk,
  input rst,
  // inputs
  input [(DATA_WIDTH_BITS-1):0] wgt,
  input wgt_valid,
  input [(DATA_WIDTH_BITS-1):0] act,
  input act_valid,

  // input coming from the right
  input [(DATA_WIDTH_BITS-1):0] accumulator_shift,
  // ctrl
  input rst_output,
  input shift_out,
  input step_en,
  // output (shift out left)
  output reg [(DATA_WIDTH_BITS-1):0] accumulator,
  output reg [(DATA_WIDTH_BITS-1):0] wgt_out,
  output reg wgt_valid_out,
  output reg [(DATA_WIDTH_BITS-1):0] act_out,
  output reg act_valid_out
);
/* 16-bit fixed-point sign-magnitude arithmetic: 1b sign, INT_BITS integer, FRAC_BITS fractional */

localparam MAG_BITS = DATA_WIDTH_BITS - 1;

wire [MAG_BITS-1:0] wgt_f = wgt[MAG_BITS-1:0];
wire [MAG_BITS-1:0] act_f = act[MAG_BITS-1:0];
wire                wgt_s = wgt[DATA_WIDTH_BITS-1];
wire                act_s = act[DATA_WIDTH_BITS-1];

// Take the unsigned product of magnitudes and align to Q(INT_BITS).(FRAC_BITS)
wire [(2*MAG_BITS)-1:0] product   = wgt_f * act_f;
wire [MAG_BITS-1:0]     product_f = product[(2*FRAC_BITS + INT_BITS - 1) : FRAC_BITS];
wire                    product_s = act_s ^ wgt_s;

// Extract magnitude and sign from the current accumulator
wire [MAG_BITS-1:0] accumulator_f = accumulator[MAG_BITS-1:0];
wire                accumulator_s = accumulator[DATA_WIDTH_BITS-1];

// Sign-magnitude accumulation using full (MAG_BITS+1)-bit sum and unsigned difference
// so magnitudes >= 2^(INT_BITS-1) (e.g. >= 64.0 for 7-bit int) do not corrupt the sign bit.
wire                opp_sign    = product_s ^ accumulator_s;
wire [MAG_BITS:0]   sum_ext     = {1'b0, accumulator_f} + {1'b0, product_f};
wire [MAG_BITS-1:0] sum_mag     = sum_ext[MAG_BITS] ? {MAG_BITS{1'b1}} : sum_ext[MAG_BITS-1:0];
wire                acc_ge_prod = (accumulator_f >= product_f);
wire [MAG_BITS-1:0] diff_mag    = acc_ge_prod ? (accumulator_f - product_f)
                                              : (product_f - accumulator_f);

wire [MAG_BITS-1:0] n_acc_f = opp_sign ? diff_mag : sum_mag;
wire                n_acc_s = (n_acc_f == {MAG_BITS{1'b0}}) ? 1'b0
                            : opp_sign ? (acc_ge_prod ? accumulator_s : product_s)
                                       : accumulator_s;

wire [(DATA_WIDTH_BITS-1):0] updated_accumulator = {n_acc_s, n_acc_f};

always @(posedge clk) begin
  if (rst || rst_output) begin
    accumulator   <= {DATA_WIDTH_BITS{1'b0}};
    wgt_out       <= {DATA_WIDTH_BITS{1'b0}};
    wgt_valid_out <= 1'b0;
    act_out       <= {DATA_WIDTH_BITS{1'b0}};
    act_valid_out <= 1'b0;
  end else if (shift_out) begin
    accumulator <= accumulator_shift;
  end else if (step_en) begin
    wgt_valid_out <= wgt_valid;
    act_valid_out <= act_valid;
    wgt_out       <= wgt;
    act_out       <= act;
    if (wgt_valid && act_valid) begin
      accumulator <= updated_accumulator;
    end
  end
end

endmodule
