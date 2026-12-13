// ============================================================================
// Beethoven-NG BitNet b1.58 Ternary Weight Unpacker (bitnet_unpack.sv)
// ============================================================================
// Parameterized pure-combinational ternary weight unpacker from a 128-bit
// AXI beat to W 2-bit ternary codes (`2'b01`=+1, `2'b11`=-1, `2'b00`/`2'b10`=0):
//   - PACK_MODE = 0 (2-bit packing):
//       4 weights/byte -> 64 weights per 128-bit beat (zero LUTs).
//   - PACK_MODE = 1 (5-in-8 base-3 packing):
//       5 weights/byte via 256x10-bit LUTROM -> 80 weights per 128-bit beat.
//       Byte b in [0..242] encodes b = d0 + 3*d1 + 9*d2 + 27*d3 + 81*d4,
//       with digit d in {0, 1, 2} mapped to {-1, 0, +1} (matches BitNet1 /
//       EuclidStellar 1-bit-LLM base-3 format). Spare codes 243..255 decode
//       safely to all zeros.
// ============================================================================

module bitnet_unpack #(
  parameter int PACK_MODE = 0,
  localparam int WIDTH_W  = (PACK_MODE == 0) ? 64 : 80
) (
  input  logic [127:0]         beat_in,
  output logic [WIDTH_W*2-1:0] wgt_out
);

  function automatic logic [9:0] decode_5in8_byte(input logic [7:0] b);
    case (b)
      8'd  0: decode_5in8_byte = 10'b1111111111;
      8'd  1: decode_5in8_byte = 10'b1111111100;
      8'd  2: decode_5in8_byte = 10'b1111111101;
      8'd  3: decode_5in8_byte = 10'b1111110011;
      8'd  4: decode_5in8_byte = 10'b1111110000;
      8'd  5: decode_5in8_byte = 10'b1111110001;
      8'd  6: decode_5in8_byte = 10'b1111110111;
      8'd  7: decode_5in8_byte = 10'b1111110100;
      8'd  8: decode_5in8_byte = 10'b1111110101;
      8'd  9: decode_5in8_byte = 10'b1111001111;
      8'd 10: decode_5in8_byte = 10'b1111001100;
      8'd 11: decode_5in8_byte = 10'b1111001101;
      8'd 12: decode_5in8_byte = 10'b1111000011;
      8'd 13: decode_5in8_byte = 10'b1111000000;
      8'd 14: decode_5in8_byte = 10'b1111000001;
      8'd 15: decode_5in8_byte = 10'b1111000111;
      8'd 16: decode_5in8_byte = 10'b1111000100;
      8'd 17: decode_5in8_byte = 10'b1111000101;
      8'd 18: decode_5in8_byte = 10'b1111011111;
      8'd 19: decode_5in8_byte = 10'b1111011100;
      8'd 20: decode_5in8_byte = 10'b1111011101;
      8'd 21: decode_5in8_byte = 10'b1111010011;
      8'd 22: decode_5in8_byte = 10'b1111010000;
      8'd 23: decode_5in8_byte = 10'b1111010001;
      8'd 24: decode_5in8_byte = 10'b1111010111;
      8'd 25: decode_5in8_byte = 10'b1111010100;
      8'd 26: decode_5in8_byte = 10'b1111010101;
      8'd 27: decode_5in8_byte = 10'b1100111111;
      8'd 28: decode_5in8_byte = 10'b1100111100;
      8'd 29: decode_5in8_byte = 10'b1100111101;
      8'd 30: decode_5in8_byte = 10'b1100110011;
      8'd 31: decode_5in8_byte = 10'b1100110000;
      8'd 32: decode_5in8_byte = 10'b1100110001;
      8'd 33: decode_5in8_byte = 10'b1100110111;
      8'd 34: decode_5in8_byte = 10'b1100110100;
      8'd 35: decode_5in8_byte = 10'b1100110101;
      8'd 36: decode_5in8_byte = 10'b1100001111;
      8'd 37: decode_5in8_byte = 10'b1100001100;
      8'd 38: decode_5in8_byte = 10'b1100001101;
      8'd 39: decode_5in8_byte = 10'b1100000011;
      8'd 40: decode_5in8_byte = 10'b1100000000;
      8'd 41: decode_5in8_byte = 10'b1100000001;
      8'd 42: decode_5in8_byte = 10'b1100000111;
      8'd 43: decode_5in8_byte = 10'b1100000100;
      8'd 44: decode_5in8_byte = 10'b1100000101;
      8'd 45: decode_5in8_byte = 10'b1100011111;
      8'd 46: decode_5in8_byte = 10'b1100011100;
      8'd 47: decode_5in8_byte = 10'b1100011101;
      8'd 48: decode_5in8_byte = 10'b1100010011;
      8'd 49: decode_5in8_byte = 10'b1100010000;
      8'd 50: decode_5in8_byte = 10'b1100010001;
      8'd 51: decode_5in8_byte = 10'b1100010111;
      8'd 52: decode_5in8_byte = 10'b1100010100;
      8'd 53: decode_5in8_byte = 10'b1100010101;
      8'd 54: decode_5in8_byte = 10'b1101111111;
      8'd 55: decode_5in8_byte = 10'b1101111100;
      8'd 56: decode_5in8_byte = 10'b1101111101;
      8'd 57: decode_5in8_byte = 10'b1101110011;
      8'd 58: decode_5in8_byte = 10'b1101110000;
      8'd 59: decode_5in8_byte = 10'b1101110001;
      8'd 60: decode_5in8_byte = 10'b1101110111;
      8'd 61: decode_5in8_byte = 10'b1101110100;
      8'd 62: decode_5in8_byte = 10'b1101110101;
      8'd 63: decode_5in8_byte = 10'b1101001111;
      8'd 64: decode_5in8_byte = 10'b1101001100;
      8'd 65: decode_5in8_byte = 10'b1101001101;
      8'd 66: decode_5in8_byte = 10'b1101000011;
      8'd 67: decode_5in8_byte = 10'b1101000000;
      8'd 68: decode_5in8_byte = 10'b1101000001;
      8'd 69: decode_5in8_byte = 10'b1101000111;
      8'd 70: decode_5in8_byte = 10'b1101000100;
      8'd 71: decode_5in8_byte = 10'b1101000101;
      8'd 72: decode_5in8_byte = 10'b1101011111;
      8'd 73: decode_5in8_byte = 10'b1101011100;
      8'd 74: decode_5in8_byte = 10'b1101011101;
      8'd 75: decode_5in8_byte = 10'b1101010011;
      8'd 76: decode_5in8_byte = 10'b1101010000;
      8'd 77: decode_5in8_byte = 10'b1101010001;
      8'd 78: decode_5in8_byte = 10'b1101010111;
      8'd 79: decode_5in8_byte = 10'b1101010100;
      8'd 80: decode_5in8_byte = 10'b1101010101;
      8'd 81: decode_5in8_byte = 10'b0011111111;
      8'd 82: decode_5in8_byte = 10'b0011111100;
      8'd 83: decode_5in8_byte = 10'b0011111101;
      8'd 84: decode_5in8_byte = 10'b0011110011;
      8'd 85: decode_5in8_byte = 10'b0011110000;
      8'd 86: decode_5in8_byte = 10'b0011110001;
      8'd 87: decode_5in8_byte = 10'b0011110111;
      8'd 88: decode_5in8_byte = 10'b0011110100;
      8'd 89: decode_5in8_byte = 10'b0011110101;
      8'd 90: decode_5in8_byte = 10'b0011001111;
      8'd 91: decode_5in8_byte = 10'b0011001100;
      8'd 92: decode_5in8_byte = 10'b0011001101;
      8'd 93: decode_5in8_byte = 10'b0011000011;
      8'd 94: decode_5in8_byte = 10'b0011000000;
      8'd 95: decode_5in8_byte = 10'b0011000001;
      8'd 96: decode_5in8_byte = 10'b0011000111;
      8'd 97: decode_5in8_byte = 10'b0011000100;
      8'd 98: decode_5in8_byte = 10'b0011000101;
      8'd 99: decode_5in8_byte = 10'b0011011111;
      8'd100: decode_5in8_byte = 10'b0011011100;
      8'd101: decode_5in8_byte = 10'b0011011101;
      8'd102: decode_5in8_byte = 10'b0011010011;
      8'd103: decode_5in8_byte = 10'b0011010000;
      8'd104: decode_5in8_byte = 10'b0011010001;
      8'd105: decode_5in8_byte = 10'b0011010111;
      8'd106: decode_5in8_byte = 10'b0011010100;
      8'd107: decode_5in8_byte = 10'b0011010101;
      8'd108: decode_5in8_byte = 10'b0000111111;
      8'd109: decode_5in8_byte = 10'b0000111100;
      8'd110: decode_5in8_byte = 10'b0000111101;
      8'd111: decode_5in8_byte = 10'b0000110011;
      8'd112: decode_5in8_byte = 10'b0000110000;
      8'd113: decode_5in8_byte = 10'b0000110001;
      8'd114: decode_5in8_byte = 10'b0000110111;
      8'd115: decode_5in8_byte = 10'b0000110100;
      8'd116: decode_5in8_byte = 10'b0000110101;
      8'd117: decode_5in8_byte = 10'b0000001111;
      8'd118: decode_5in8_byte = 10'b0000001100;
      8'd119: decode_5in8_byte = 10'b0000001101;
      8'd120: decode_5in8_byte = 10'b0000000011;
      8'd121: decode_5in8_byte = 10'b0000000000;
      8'd122: decode_5in8_byte = 10'b0000000001;
      8'd123: decode_5in8_byte = 10'b0000000111;
      8'd124: decode_5in8_byte = 10'b0000000100;
      8'd125: decode_5in8_byte = 10'b0000000101;
      8'd126: decode_5in8_byte = 10'b0000011111;
      8'd127: decode_5in8_byte = 10'b0000011100;
      8'd128: decode_5in8_byte = 10'b0000011101;
      8'd129: decode_5in8_byte = 10'b0000010011;
      8'd130: decode_5in8_byte = 10'b0000010000;
      8'd131: decode_5in8_byte = 10'b0000010001;
      8'd132: decode_5in8_byte = 10'b0000010111;
      8'd133: decode_5in8_byte = 10'b0000010100;
      8'd134: decode_5in8_byte = 10'b0000010101;
      8'd135: decode_5in8_byte = 10'b0001111111;
      8'd136: decode_5in8_byte = 10'b0001111100;
      8'd137: decode_5in8_byte = 10'b0001111101;
      8'd138: decode_5in8_byte = 10'b0001110011;
      8'd139: decode_5in8_byte = 10'b0001110000;
      8'd140: decode_5in8_byte = 10'b0001110001;
      8'd141: decode_5in8_byte = 10'b0001110111;
      8'd142: decode_5in8_byte = 10'b0001110100;
      8'd143: decode_5in8_byte = 10'b0001110101;
      8'd144: decode_5in8_byte = 10'b0001001111;
      8'd145: decode_5in8_byte = 10'b0001001100;
      8'd146: decode_5in8_byte = 10'b0001001101;
      8'd147: decode_5in8_byte = 10'b0001000011;
      8'd148: decode_5in8_byte = 10'b0001000000;
      8'd149: decode_5in8_byte = 10'b0001000001;
      8'd150: decode_5in8_byte = 10'b0001000111;
      8'd151: decode_5in8_byte = 10'b0001000100;
      8'd152: decode_5in8_byte = 10'b0001000101;
      8'd153: decode_5in8_byte = 10'b0001011111;
      8'd154: decode_5in8_byte = 10'b0001011100;
      8'd155: decode_5in8_byte = 10'b0001011101;
      8'd156: decode_5in8_byte = 10'b0001010011;
      8'd157: decode_5in8_byte = 10'b0001010000;
      8'd158: decode_5in8_byte = 10'b0001010001;
      8'd159: decode_5in8_byte = 10'b0001010111;
      8'd160: decode_5in8_byte = 10'b0001010100;
      8'd161: decode_5in8_byte = 10'b0001010101;
      8'd162: decode_5in8_byte = 10'b0111111111;
      8'd163: decode_5in8_byte = 10'b0111111100;
      8'd164: decode_5in8_byte = 10'b0111111101;
      8'd165: decode_5in8_byte = 10'b0111110011;
      8'd166: decode_5in8_byte = 10'b0111110000;
      8'd167: decode_5in8_byte = 10'b0111110001;
      8'd168: decode_5in8_byte = 10'b0111110111;
      8'd169: decode_5in8_byte = 10'b0111110100;
      8'd170: decode_5in8_byte = 10'b0111110101;
      8'd171: decode_5in8_byte = 10'b0111001111;
      8'd172: decode_5in8_byte = 10'b0111001100;
      8'd173: decode_5in8_byte = 10'b0111001101;
      8'd174: decode_5in8_byte = 10'b0111000011;
      8'd175: decode_5in8_byte = 10'b0111000000;
      8'd176: decode_5in8_byte = 10'b0111000001;
      8'd177: decode_5in8_byte = 10'b0111000111;
      8'd178: decode_5in8_byte = 10'b0111000100;
      8'd179: decode_5in8_byte = 10'b0111000101;
      8'd180: decode_5in8_byte = 10'b0111011111;
      8'd181: decode_5in8_byte = 10'b0111011100;
      8'd182: decode_5in8_byte = 10'b0111011101;
      8'd183: decode_5in8_byte = 10'b0111010011;
      8'd184: decode_5in8_byte = 10'b0111010000;
      8'd185: decode_5in8_byte = 10'b0111010001;
      8'd186: decode_5in8_byte = 10'b0111010111;
      8'd187: decode_5in8_byte = 10'b0111010100;
      8'd188: decode_5in8_byte = 10'b0111010101;
      8'd189: decode_5in8_byte = 10'b0100111111;
      8'd190: decode_5in8_byte = 10'b0100111100;
      8'd191: decode_5in8_byte = 10'b0100111101;
      8'd192: decode_5in8_byte = 10'b0100110011;
      8'd193: decode_5in8_byte = 10'b0100110000;
      8'd194: decode_5in8_byte = 10'b0100110001;
      8'd195: decode_5in8_byte = 10'b0100110111;
      8'd196: decode_5in8_byte = 10'b0100110100;
      8'd197: decode_5in8_byte = 10'b0100110101;
      8'd198: decode_5in8_byte = 10'b0100001111;
      8'd199: decode_5in8_byte = 10'b0100001100;
      8'd200: decode_5in8_byte = 10'b0100001101;
      8'd201: decode_5in8_byte = 10'b0100000011;
      8'd202: decode_5in8_byte = 10'b0100000000;
      8'd203: decode_5in8_byte = 10'b0100000001;
      8'd204: decode_5in8_byte = 10'b0100000111;
      8'd205: decode_5in8_byte = 10'b0100000100;
      8'd206: decode_5in8_byte = 10'b0100000101;
      8'd207: decode_5in8_byte = 10'b0100011111;
      8'd208: decode_5in8_byte = 10'b0100011100;
      8'd209: decode_5in8_byte = 10'b0100011101;
      8'd210: decode_5in8_byte = 10'b0100010011;
      8'd211: decode_5in8_byte = 10'b0100010000;
      8'd212: decode_5in8_byte = 10'b0100010001;
      8'd213: decode_5in8_byte = 10'b0100010111;
      8'd214: decode_5in8_byte = 10'b0100010100;
      8'd215: decode_5in8_byte = 10'b0100010101;
      8'd216: decode_5in8_byte = 10'b0101111111;
      8'd217: decode_5in8_byte = 10'b0101111100;
      8'd218: decode_5in8_byte = 10'b0101111101;
      8'd219: decode_5in8_byte = 10'b0101110011;
      8'd220: decode_5in8_byte = 10'b0101110000;
      8'd221: decode_5in8_byte = 10'b0101110001;
      8'd222: decode_5in8_byte = 10'b0101110111;
      8'd223: decode_5in8_byte = 10'b0101110100;
      8'd224: decode_5in8_byte = 10'b0101110101;
      8'd225: decode_5in8_byte = 10'b0101001111;
      8'd226: decode_5in8_byte = 10'b0101001100;
      8'd227: decode_5in8_byte = 10'b0101001101;
      8'd228: decode_5in8_byte = 10'b0101000011;
      8'd229: decode_5in8_byte = 10'b0101000000;
      8'd230: decode_5in8_byte = 10'b0101000001;
      8'd231: decode_5in8_byte = 10'b0101000111;
      8'd232: decode_5in8_byte = 10'b0101000100;
      8'd233: decode_5in8_byte = 10'b0101000101;
      8'd234: decode_5in8_byte = 10'b0101011111;
      8'd235: decode_5in8_byte = 10'b0101011100;
      8'd236: decode_5in8_byte = 10'b0101011101;
      8'd237: decode_5in8_byte = 10'b0101010011;
      8'd238: decode_5in8_byte = 10'b0101010000;
      8'd239: decode_5in8_byte = 10'b0101010001;
      8'd240: decode_5in8_byte = 10'b0101010111;
      8'd241: decode_5in8_byte = 10'b0101010100;
      8'd242: decode_5in8_byte = 10'b0101010101;
      default: decode_5in8_byte = 10'b0000000000;
    endcase
  endfunction

  generate
    if (PACK_MODE == 0) begin : gen_2bit
      assign wgt_out = beat_in;
    end else begin : gen_5in8
      genvar k;
      for (k = 0; k < 16; k++) begin : gen_byte
        assign wgt_out[k*10 +: 10] = decode_5in8_byte(beat_in[k*8 +: 8]);
      end
    end
  endgenerate

endmodule
