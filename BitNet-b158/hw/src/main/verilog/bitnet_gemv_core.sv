// ============================================================================
// Beethoven-NG BitNet b1.58 Ternary GEMV Core (bitnet_gemv_core.sv)
// ============================================================================
// Zero-DSP, II=1 streaming ternary matrix-vector engine supporting both:
//   - PACK_MODE = 0: 2-bit weight packing (4 weights/byte -> 64 MACs/cycle)
//   - PACK_MODE = 1: 5-in-8 base-3 packing (5 weights/byte -> 80 MACs/cycle)
//
// Commands (both empty completion acks):
//   - load_act(act_addr, n_cols):
//       Streams ceil(n_cols/16) 128-bit beats of INT8 activations over
//       `act_in` into `SUB_BEATS` parallel wide BRAM banks (512b or 640b/row),
//       masking/zeroing tail slots [n_cols .. ceil(n_cols/W)*W) so non-aligned
//       n_cols needs zero hot-path masking during GEMV.
//   - run_gemv(wgt_addr, out_addr, n_rows, n_cols):
//       Streams n_rows * ceil(n_cols/W) 128-bit weight beats over `wgt_in`,
//       unpacks via `bitnet_unpack`, reads all W INT8 activations in 1 cycle
//       from on-chip BRAM, reduces through `bitnet_adder_tree` (0 DSP48E2),
//       accumulates each row into signed INT32, writes n_rows INT32 results
//       to `out_vec`, and acknowledges ONLY after `out_vec_is_flushed` and
//       `!wgt_in_in_progress`.
// ============================================================================

(*
  bng_clock  = "clk",
  bng_reset  = "rst_n:sync_low",
  bng_cmd    = "load_act, run_gemv",
  bng_stream = "act_in, wgt_in, out_vec",
  bng_addr   = "load_act.act_addr:r, run_gemv.wgt_addr:r, run_gemv.out_addr:w"
*)
(* use_dsp = "no" *)
module bitnet_gemv_core #(
  parameter int PACK_MODE = 0,
  parameter int MAX_COLS  = 8192,
  parameter int ADDR_W    = 48
) (
  input  logic               clk,
  input  logic               rst_n,

  // ---- Command 0: load_act (empty ack) -------------------------------------
  input  logic               cmd_load_act_valid,
  output logic               cmd_load_act_ready,
  input  logic [ADDR_W-1:0]  cmd_load_act_act_addr,
  input  logic [31:0]        cmd_load_act_n_cols,
  output logic               resp_load_act_valid,
  input  logic               resp_load_act_ready,

  // ---- Command 1: run_gemv (empty ack) -------------------------------------
  input  logic               cmd_run_gemv_valid,
  output logic               cmd_run_gemv_ready,
  input  logic [ADDR_W-1:0]  cmd_run_gemv_wgt_addr,
  input  logic [ADDR_W-1:0]  cmd_run_gemv_out_addr,
  input  logic [31:0]        cmd_run_gemv_n_rows,
  input  logic [31:0]        cmd_run_gemv_n_cols,
  output logic               resp_run_gemv_valid,
  input  logic               resp_run_gemv_ready,

  // ---- Read Stream: act_in (128-bit, 16x INT8 activations/beat) ------------
  output logic               act_in_req_valid,
  input  logic               act_in_req_ready,
  output logic [ADDR_W-1:0]  act_in_req_addr,
  output logic [31:0]        act_in_req_len,
  input  logic               act_in_data_valid,
  output logic               act_in_data_ready,
  input  logic [127:0]       act_in_data,
  input  logic               act_in_in_progress,

  // ---- Read Stream: wgt_in (128-bit, 64 or 80 packed ternary weights/beat) -
  output logic               wgt_in_req_valid,
  input  logic               wgt_in_req_ready,
  output logic [ADDR_W-1:0]  wgt_in_req_addr,
  output logic [31:0]        wgt_in_req_len,
  input  logic               wgt_in_data_valid,
  output logic               wgt_in_data_ready,
  input  logic [127:0]       wgt_in_data,
  input  logic               wgt_in_in_progress,

  // ---- Write Stream: out_vec (32-bit, signed INT32 row results) ------------
  output logic               out_vec_req_valid,
  input  logic               out_vec_req_ready,
  output logic [ADDR_W-1:0]  out_vec_req_addr,
  output logic [31:0]        out_vec_req_len,
  output logic               out_vec_data_valid,
  input  logic               out_vec_data_ready,
  output logic [31:0]        out_vec_data,
  input  logic               out_vec_is_flushed
);

  // --------------------------------------------------------------------------
  // Derived Geometry Constants
  // --------------------------------------------------------------------------
  localparam int W         = (PACK_MODE == 0) ? 64 : 80;
  localparam int SUB_BEATS = W / 16;                         // 4 (2-bit) or 5 (5-in-8)
  localparam int SUB_W     = $clog2(SUB_BEATS);              // 2 or 3
  localparam int RAW_ROWS  = (MAX_COLS + W - 1) / W;         // 128 or 103
  localparam int ROW_AW    = (RAW_ROWS <= 2) ? 1 : $clog2(RAW_ROWS); // 7
  localparam int ACT_DEPTH = 1 << ROW_AW;                    // 128
  localparam int ACT_ROW_W = W * 8;                          // 512 or 640
  localparam int WGT_ROW_W = W * 2;                          // 128 or 160

  localparam int FIFO_AW    = 4;
  localparam int FIFO_DEPTH = 1 << FIFO_AW;                  // 16

  // --------------------------------------------------------------------------
  // FSM States
  // --------------------------------------------------------------------------
  typedef enum logic [3:0] {
    ST_IDLE       = 4'd0,
    ST_LOAD_REQ   = 4'd1,
    ST_LOAD_DATA  = 4'd2,
    ST_LOAD_PAD   = 4'd3,
    ST_LOAD_FLUSH = 4'd4,
    ST_LOAD_RESP  = 4'd5,
    ST_GEMV_PREP  = 4'd6,
    ST_GEMV_REQ   = 4'd7,
    ST_GEMV_RUN   = 4'd8,
    ST_GEMV_FLUSH = 4'd9,
    ST_GEMV_RESP  = 4'd10
  } state_t;

  state_t state_q;

  // --------------------------------------------------------------------------
  // Command Latches & Control Registers
  // --------------------------------------------------------------------------
  logic [ADDR_W-1:0] act_addr_q;
  logic [31:0]       act_n_cols_q;
  logic [27:0]       act_dma_beats_q;
  logic [27:0]       act_beat_idx_q;
  logic [ROW_AW-1:0] act_wr_row_q;
  logic [SUB_W-1:0]  act_wr_bank_q;

  logic [ADDR_W-1:0] wgt_addr_q;
  logic [ADDR_W-1:0] out_addr_q;
  logic [31:0]       n_rows_q;
  logic [31:0]       gemv_n_cols_q;
  logic [ROW_AW:0]   beats_per_row_q;   // 1..128 (8 bits)
  logic [3:0]        prep_step_q;
  logic [27:0]       total_wgt_beats_q;
  logic [27:0]       wgt_beats_fed_q;
  logic [ROW_AW-1:0] col_grp_q;
  logic [31:0]       rows_done_q;
  logic              wgt_req_sent_q;
  logic              out_req_sent_q;

  // --------------------------------------------------------------------------
  // Wide On-Chip Activation BRAM (SUB_BEATS x [ACT_DEPTH x 128b])
  // --------------------------------------------------------------------------
  logic                 act_wr_en;
  logic [127:0]         act_wr_data;
  logic                 act_rd_en;
  logic [ROW_AW-1:0]    act_rd_row;
  logic [ACT_ROW_W-1:0] act_rd_row_data;

  // Mask tail activation bytes >= act_n_cols_q on the final incoming beat.
  logic [127:0] masked_act_beat;
  always_comb begin
    for (int b = 0; b < 16; b++) begin
      logic [31:0] col_pos;
      col_pos = {act_beat_idx_q, 4'd0} + 32'(b);
      if (col_pos < act_n_cols_q) begin
        masked_act_beat[b*8 +: 8] = act_in_data[b*8 +: 8];
      end else begin
        masked_act_beat[b*8 +: 8] = 8'd0;
      end
    end
  end

  assign act_wr_en   = ((state_q == ST_LOAD_DATA) && act_in_data_valid) ||
                       (state_q == ST_LOAD_PAD);
  assign act_wr_data = (state_q == ST_LOAD_DATA) ? masked_act_beat : 128'd0;

  genvar gb;
  generate
    for (gb = 0; gb < SUB_BEATS; gb++) begin : gen_act_bank
      (* ram_style = "block" *)
      logic [127:0] mem [0:ACT_DEPTH-1];
      always_ff @(posedge clk) begin
        if (act_wr_en && (act_wr_bank_q == SUB_W'(gb))) begin
          mem[act_wr_row_q] <= act_wr_data;
        end
        if (act_rd_en) begin
          act_rd_row_data[gb*128 +: 128] <= mem[act_rd_row];
        end
      end
    end
  endgenerate

  // --------------------------------------------------------------------------
  // Weight Unpacker + Stage-1 Alignment Register (in parallel with BRAM read)
  // --------------------------------------------------------------------------
  logic [WGT_ROW_W-1:0] unpacked_wgt_c;
  bitnet_unpack #(
    .PACK_MODE (PACK_MODE)
  ) u_unpack (
    .beat_in (wgt_in_data),
    .wgt_out (unpacked_wgt_c)
  );

  logic [WGT_ROW_W-1:0] s1_wgt_q;
  logic                 s1_valid_q;
  logic                 s1_first_q;
  logic                 s1_last_q;

  // --------------------------------------------------------------------------
  // Output Result FIFO (Depth 16 x 32-bit, zero-bubble drain to out_vec)
  // --------------------------------------------------------------------------
  logic [31:0]        fifo_mem [0:FIFO_DEPTH-1];
  logic [FIFO_AW-1:0] fifo_wptr_q;
  logic [FIFO_AW-1:0] fifo_rptr_q;
  logic [FIFO_AW:0]   fifo_cnt_q;
  logic               fifo_full;
  logic               fifo_empty;
  logic               fifo_push;
  logic [31:0]        fifo_push_data;
  logic               fifo_pop;

  assign fifo_full  = (fifo_cnt_q == (FIFO_AW + 1)'(FIFO_DEPTH));
  assign fifo_empty = (fifo_cnt_q == '0);

  assign out_vec_data_valid = !fifo_empty;
  assign out_vec_data       = fifo_mem[fifo_rptr_q];
  assign fifo_pop           = out_vec_data_valid && out_vec_data_ready;

  // Global pipeline advance: strictly registered condition (zero comb path
  // from out_vec_data_ready into the 64/80-way adder tree).
  logic pipe_en;
  assign pipe_en = !fifo_full;

  // Issue weight beats whenever running, beats remain, and pipeline can advance.
  logic wgt_need_more;
  logic wgt_fire;
  assign wgt_need_more     = (state_q == ST_GEMV_RUN) && (wgt_beats_fed_q < total_wgt_beats_q);
  assign wgt_in_data_ready = wgt_need_more && pipe_en;
  assign wgt_fire          = wgt_need_more && wgt_in_data_valid && pipe_en;

  assign act_rd_en  = pipe_en;
  assign act_rd_row = col_grp_q;

  always_ff @(posedge clk) begin
    if (!rst_n) begin
      s1_valid_q <= 1'b0;
      s1_first_q <= 1'b0;
      s1_last_q  <= 1'b0;
      s1_wgt_q   <= '0;
    end else if (pipe_en) begin
      if (wgt_fire) begin
        s1_valid_q <= 1'b1;
        s1_first_q <= (col_grp_q == '0);
        s1_last_q  <= ({1'b0, col_grp_q} + (ROW_AW + 1)'(1) == beats_per_row_q);
        s1_wgt_q   <= unpacked_wgt_c;
      end else begin
        s1_valid_q <= 1'b0;
        s1_first_q <= 1'b0;
        s1_last_q  <= 1'b0;
      end
    end
  end

  // --------------------------------------------------------------------------
  // Pipelined Ternary Adder Tree (4 stages, 0 DSP48E2)
  // --------------------------------------------------------------------------
  logic               tree_valid;
  logic               tree_first;
  logic               tree_last;
  logic signed [19:0] tree_sum;

  bitnet_adder_tree #(
    .WIDTH_W (W)
  ) u_adder_tree (
    .clk           (clk),
    .rst_n         (rst_n),
    .pipe_en       (pipe_en),
    .in_valid      (s1_valid_q),
    .in_row_first  (s1_first_q),
    .in_row_last   (s1_last_q),
    .in_act        (act_rd_row_data),
    .in_wgt        (s1_wgt_q),
    .out_valid     (tree_valid),
    .out_row_first (tree_first),
    .out_row_last  (tree_last),
    .out_sum       (tree_sum)
  );

  // --------------------------------------------------------------------------
  // Row Accumulator (INT32) -> Output FIFO
  // --------------------------------------------------------------------------
  logic signed [31:0] row_acc_q;
  logic signed [31:0] row_acc_next;

  assign row_acc_next   = (tree_first ? 32'sd0 : row_acc_q) + {{12{tree_sum[19]}}, tree_sum};
  assign fifo_push      = pipe_en && tree_valid && tree_last;
  assign fifo_push_data = row_acc_next;

  always_ff @(posedge clk) begin
    if (!rst_n) begin
      row_acc_q   <= 32'sd0;
      fifo_wptr_q <= '0;
      fifo_rptr_q <= '0;
      fifo_cnt_q  <= '0;
    end else begin
      if (pipe_en && tree_valid) begin
        row_acc_q <= row_acc_next;
      end
      if (fifo_push) begin
        fifo_mem[fifo_wptr_q] <= fifo_push_data;
        fifo_wptr_q           <= fifo_wptr_q + FIFO_AW'(1);
      end
      if (fifo_pop) begin
        fifo_rptr_q <= fifo_rptr_q + FIFO_AW'(1);
      end
      case ({fifo_push, fifo_pop})
        2'b10:   fifo_cnt_q <= fifo_cnt_q + (FIFO_AW + 1)'(1);
        2'b01:   fifo_cnt_q <= fifo_cnt_q - (FIFO_AW + 1)'(1);
        default: fifo_cnt_q <= fifo_cnt_q;
      endcase
    end
  end

  // --------------------------------------------------------------------------
  // Helper: ceil(n_cols / W) without DSPs (exact for n_cols in [0 .. 8192])
  // --------------------------------------------------------------------------
  logic [ROW_AW:0] calc_beats_per_row;
  generate
    if (PACK_MODE == 0) begin : gen_bpr_2bit
      // ceil(n_cols / 64): valid for n_cols <= 8192 (14-bit sum fits in [13:6])
      logic [13:0] b64_sum;
      assign b64_sum            = gemv_n_cols_q[13:0] + 14'd63;
      assign calc_beats_per_row = b64_sum[6 +: (ROW_AW + 1)];
      logic _unused_bpr;
      assign _unused_bpr = &{1'b0, b64_sum[5:0]};
    end else begin : gen_bpr_5in8
      // ceil(n_cols / 80) = ceil(ceil(n_cols / 16) / 5)
      // Exact reciprocal for k in [0..512]: ((k + 4) * 205) >> 10
      // 205 = 128 + 64 + 8 + 4 + 1 (pure shift-add, zero DSPs)
      logic [13:0] n16_sum;
      logic [17:0] k_plus_4;
      logic [17:0] prod205;
      assign n16_sum  = gemv_n_cols_q[13:0] + 14'd15;
      assign k_plus_4 = {8'd0, n16_sum[13:4]} + 18'd4;
      assign prod205  = (k_plus_4 << 7) + (k_plus_4 << 6) + (k_plus_4 << 3) +
                        (k_plus_4 << 2) + k_plus_4;
      assign calc_beats_per_row = prod205[10 +: (ROW_AW + 1)];
      logic _unused_bpr;
      assign _unused_bpr = &{1'b0, n16_sum[3:0], prod205[9:0]};
    end
  endgenerate

  // --------------------------------------------------------------------------
  // Command & Stream Request Handshakes
  // --------------------------------------------------------------------------
  // Mutually exclusive acceptance when IDLE (priority: load_act over run_gemv).
  assign cmd_load_act_ready = (state_q == ST_IDLE);
  assign cmd_run_gemv_ready = (state_q == ST_IDLE) && !cmd_load_act_valid;

  assign resp_load_act_valid = (state_q == ST_LOAD_RESP);
  assign resp_run_gemv_valid = (state_q == ST_GEMV_RESP);

  assign act_in_req_valid  = (state_q == ST_LOAD_REQ);
  assign act_in_req_addr   = act_addr_q;
  assign act_in_req_len    = {act_dma_beats_q, 4'b0000};
  assign act_in_data_ready = (state_q == ST_LOAD_DATA);

  assign wgt_in_req_valid  = (state_q == ST_GEMV_REQ) && !wgt_req_sent_q;
  assign wgt_in_req_addr   = wgt_addr_q;
  assign wgt_in_req_len    = {total_wgt_beats_q, 4'b0000};

  assign out_vec_req_valid = (state_q == ST_GEMV_REQ) && !out_req_sent_q;
  assign out_vec_req_addr  = out_addr_q;
  assign out_vec_req_len   = {n_rows_q[29:0], 2'b00};

  // Silence unused upper bits under Verilator -Wall.
  logic _unused_ok;
  assign _unused_ok = &{1'b0, n_rows_q[31:30], gemv_n_cols_q[31:14]};

  // --------------------------------------------------------------------------
  // Main Control FSM
  // --------------------------------------------------------------------------
  always_ff @(posedge clk) begin
    if (!rst_n) begin
      state_q           <= ST_IDLE;
      act_addr_q        <= '0;
      act_n_cols_q      <= 32'd0;
      act_dma_beats_q   <= 28'd0;
      act_beat_idx_q    <= 28'd0;
      act_wr_row_q      <= '0;
      act_wr_bank_q     <= '0;
      wgt_addr_q        <= '0;
      out_addr_q        <= '0;
      n_rows_q          <= 32'd0;
      gemv_n_cols_q     <= 32'd0;
      beats_per_row_q   <= '0;
      prep_step_q       <= 4'd0;
      total_wgt_beats_q <= 28'd0;
      wgt_beats_fed_q   <= 28'd0;
      col_grp_q         <= '0;
      rows_done_q       <= 32'd0;
      wgt_req_sent_q    <= 1'b0;
      out_req_sent_q    <= 1'b0;
    end else begin
      case (state_q)
        ST_IDLE: begin
          if (cmd_load_act_valid) begin
            act_addr_q      <= cmd_load_act_act_addr;
            act_n_cols_q    <= cmd_load_act_n_cols;
            act_dma_beats_q <= cmd_load_act_n_cols[31:4] +
                               {27'd0, (cmd_load_act_n_cols[3:0] != 4'd0)};
            if (cmd_load_act_n_cols == 32'd0) begin
              state_q <= ST_LOAD_RESP;
            end else begin
              state_q <= ST_LOAD_REQ;
            end
          end else if (cmd_run_gemv_valid) begin
            wgt_addr_q        <= cmd_run_gemv_wgt_addr;
            out_addr_q        <= cmd_run_gemv_out_addr;
            n_rows_q          <= cmd_run_gemv_n_rows;
            gemv_n_cols_q     <= cmd_run_gemv_n_cols;
            prep_step_q       <= 4'd0;
            total_wgt_beats_q <= 28'd0;
            if ((cmd_run_gemv_n_rows == 32'd0) || (cmd_run_gemv_n_cols == 32'd0)) begin
              state_q <= ST_GEMV_RESP;
            end else begin
              state_q <= ST_GEMV_PREP;
            end
          end
        end

        // ---- load_act path -------------------------------------------------
        ST_LOAD_REQ: begin
          if (act_in_req_ready) begin
            act_beat_idx_q <= 28'd0;
            act_wr_row_q   <= '0;
            act_wr_bank_q  <= '0;
            state_q        <= ST_LOAD_DATA;
          end
        end

        ST_LOAD_DATA: begin
          if (act_in_data_valid) begin
            logic last_beat;
            logic last_bank;
            last_beat = (act_beat_idx_q + 28'd1 == act_dma_beats_q);
            last_bank = (act_wr_bank_q == SUB_W'(SUB_BEATS - 1));
            act_beat_idx_q <= act_beat_idx_q + 28'd1;

            if (last_bank) begin
              act_wr_bank_q <= '0;
              act_wr_row_q  <= act_wr_row_q + ROW_AW'(1);
            end else begin
              act_wr_bank_q <= act_wr_bank_q + SUB_W'(1);
            end

            if (last_beat) begin
              state_q <= last_bank ? ST_LOAD_FLUSH : ST_LOAD_PAD;
            end
          end
        end

        ST_LOAD_PAD: begin
          if (act_wr_bank_q == SUB_W'(SUB_BEATS - 1)) begin
            act_wr_bank_q <= '0;
            act_wr_row_q  <= act_wr_row_q + ROW_AW'(1);
            state_q       <= ST_LOAD_FLUSH;
          end else begin
            act_wr_bank_q <= act_wr_bank_q + SUB_W'(1);
          end
        end

        ST_LOAD_FLUSH: begin
          if (!act_in_in_progress) begin
            state_q <= ST_LOAD_RESP;
          end
        end

        ST_LOAD_RESP: begin
          if (resp_load_act_ready) begin
            state_q <= ST_IDLE;
          end
        end

        // ---- run_gemv path -------------------------------------------------
        // Step 0 latches beats_per_row; steps 1..(ROW_AW+1) perform a zero-DSP
        // shift-and-add multiply total_wgt_beats = n_rows * beats_per_row.
        ST_GEMV_PREP: begin
          if (prep_step_q == 4'd0) begin
            beats_per_row_q   <= calc_beats_per_row;
            total_wgt_beats_q <= 28'd0;
            prep_step_q       <= 4'd1;
          end else begin
            logic [2:0] bit_idx;
            bit_idx = prep_step_q[2:0] - 3'd1;
            if (beats_per_row_q[bit_idx]) begin
              total_wgt_beats_q <= total_wgt_beats_q + (n_rows_q[27:0] << bit_idx);
            end
            if (prep_step_q == 4'(ROW_AW + 1)) begin
              wgt_req_sent_q <= 1'b0;
              out_req_sent_q <= 1'b0;
              state_q        <= ST_GEMV_REQ;
            end else begin
              prep_step_q <= prep_step_q + 4'd1;
            end
          end
        end

        ST_GEMV_REQ: begin
          logic wgt_done_now;
          logic out_done_now;
          wgt_done_now = wgt_req_sent_q || (wgt_in_req_valid && wgt_in_req_ready);
          out_done_now = out_req_sent_q || (out_vec_req_valid && out_vec_req_ready);
          wgt_req_sent_q <= wgt_done_now;
          out_req_sent_q <= out_done_now;
          if (wgt_done_now && out_done_now) begin
            wgt_beats_fed_q <= 28'd0;
            col_grp_q       <= '0;
            rows_done_q     <= 32'd0;
            state_q         <= ST_GEMV_RUN;
          end
        end

        ST_GEMV_RUN: begin
          if (wgt_fire) begin
            wgt_beats_fed_q <= wgt_beats_fed_q + 28'd1;
            if ({1'b0, col_grp_q} + (ROW_AW + 1)'(1) == beats_per_row_q) begin
              col_grp_q <= '0;
            end else begin
              col_grp_q <= col_grp_q + ROW_AW'(1);
            end
          end

          if (fifo_push) begin
            rows_done_q <= rows_done_q + 32'd1;
          end

          // All rows computed AND drained into out_vec DMA writer.
          if ((rows_done_q == n_rows_q) && fifo_empty) begin
            state_q <= ST_GEMV_FLUSH;
          end
        end

        ST_GEMV_FLUSH: begin
          if (out_vec_is_flushed && !wgt_in_in_progress) begin
            state_q <= ST_GEMV_RESP;
          end
        end

        ST_GEMV_RESP: begin
          if (resp_run_gemv_ready) begin
            state_q <= ST_IDLE;
          end
        end

        default: state_q <= ST_IDLE;
      endcase
    end
  end

endmodule
