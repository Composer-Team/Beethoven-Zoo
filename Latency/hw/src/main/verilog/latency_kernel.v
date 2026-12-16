// latency_kernel -- framework-neutral compute kernel of the `Latency` benchmark.
//
// Shared byte-for-byte by Legacy Beethoven (Beethoven-Zoo/Latency) and
// Beethoven-NG (examples/bench_latency); only the thin per-framework wrapper
// around it differs. Accepts one request, waits `delay_cycles` clock cycles
// (0 = respond on the next cycle: an empty round trip), then raises
// `done_valid` until it is accepted.
//
// Plain Verilog-2001 so both frameworks' toolchains accept it unchanged.
module latency_kernel (
  input             clk,
  input             rst,          // synchronous, active high

  input             start_valid,
  output            start_ready,
  input      [31:0] delay_cycles,

  output            done_valid,
  input             done_ready
);
  localparam S_IDLE  = 2'd0,
             S_COUNT = 2'd1,
             S_DONE  = 2'd2;

  reg [1:0]  state;
  reg [31:0] remaining;

  assign start_ready = (state == S_IDLE);
  assign done_valid  = (state == S_DONE);

  always @(posedge clk) begin
    if (rst) begin
      state     <= S_IDLE;
      remaining <= 32'd0;
    end else begin
      case (state)
        S_IDLE: if (start_valid) begin
          remaining <= delay_cycles;
          state     <= (delay_cycles == 32'd0) ? S_DONE : S_COUNT;
        end
        S_COUNT: begin
          remaining <= remaining - 32'd1;
          if (remaining == 32'd1) state <= S_DONE;
        end
        S_DONE: if (done_ready) state <= S_IDLE;
        default: state <= S_IDLE;
      endcase
    end
  end
endmodule
