module ShiftReg #(parameter WIDTH = 8, DEPTH = 2)(
  input clk,
  input rst,
  input en,
  input [WIDTH-1:0] d_in,
  output [WIDTH-1:0] d_out
);

reg [WIDTH-1:0] shreg [0:DEPTH-1];
assign d_out = shreg[DEPTH-1];

integer i;
always @(posedge clk) begin
  if (rst) begin
    for (i = 0; i < DEPTH; i = i + 1) begin
      shreg[i] <= {WIDTH{1'b0}};
    end
  end else if (en) begin
    shreg[0] <= d_in;
    for (i = 1; i < DEPTH; i = i + 1) begin
      shreg[i] <= shreg[i-1];
    end
  end
end

endmodule
