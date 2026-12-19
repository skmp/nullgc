// crl_pe: the pixel engine's colour path for one pixel, combinational (docs/fpga/SIM.md; COMMANDS.md 6.6; the C model's
// mdl_pe_px in fpga/model/mdl_tsp.cpp, which is bit exact with sw_pe.cpp's pixel()):
//   fog       src = (src * (256 - f) + fog colour * f + 128) >> 8 on r, g, b; f (0..256) comes with the pixel (the TSP
//             computes it once a quad: gx_fog_factor, setup/fog.h), 0 when fog is off, which leaves src unchanged
//   dst       the tile buffer word decoded by the EFB format (RGB8, RGBA6, RGB565; alpha 255 without one)
//   blend     blend: (src * sf + dst * df) >> 8, one sum, cut, saturated, factors 0, 1 (256), the other colour, src
//             alpha, dst alpha, each inverted by 255 - v, v + (v >> 7); logic op; else copy. BP_BLEND bit 11 (subtract
//             in the docs) does nothing, as measured on a Wii
//   dst alpha alpha = the constant (BP_CONST_ALPHA bit 8)
//   dither    RGBA6 / RGB565 only: v + (bayer << (k - 2)) - (v >> (8 - k)), k = the bits dropped (2 or 3)
//   encode    by the EFB format; the write mask is applied by the caller (crl_tpe)
// The whole path is one stage here. It has not been timed: a real core at 100 MHz would split it after the decode and
// the multipliers.
module crl_pe (
  input  logic [2:0]  fmt,      // BP_PE_CTRL bits 0-2
  input  logic [23:0] bm,       // BP_BLEND
  input  logic [23:0] ca,       // BP_CONST_ALPHA
  input  logic [23:0] fogc,     // BP_FOG_COLOR
  input  logic [31:0] src,      // r [7:0], g [15:8], b [23:16], a [31:24]
  input  logic [8:0]  f,        // fog factor
  input  logic        px,       // x & 1
  input  logic        py,       // y & 1
  input  logic [23:0] dst,      // the tile buffer word
  output logic [23:0] nv        // the encoded pixel
);
  function automatic logic [8:0] bfac(input logic [2:0] fs, input logic [7:0] sc, input logic [7:0] dc,
                                      input logic [7:0] sa, input logic [7:0] da, input logic is_src);
    logic [7:0] v;
    case (fs)
      3'd0: return 9'd0;
      3'd1: return 9'd256;
      3'd2: v = is_src ? dc : sc;
      3'd3: v = ~(is_src ? dc : sc);
      3'd4: v = sa;
      3'd5: v = ~sa;
      3'd6: v = da;
      default: v = ~da;
    endcase
    return {1'b0, v} + {8'd0, v[7]};
  endfunction

  function automatic logic [7:0] lop8(input logic [3:0] op, input logic [7:0] s, input logic [7:0] d);
    case (op)
      4'd0:  return 8'd0;
      4'd1:  return s & d;
      4'd2:  return s & ~d;
      4'd3:  return s;
      4'd4:  return ~s & d;
      4'd5:  return d;
      4'd6:  return s ^ d;
      4'd7:  return s | d;
      4'd8:  return ~(s | d);
      4'd9:  return ~(s ^ d);
      4'd10: return ~d;
      4'd11: return s | ~d;
      4'd12: return ~s;
      4'd13: return ~s | d;
      4'd14: return ~(s & d);
      default: return 8'hFF;
    endcase
  endfunction

  logic       blend, lop_en, dith;
  logic [2:0] sf, df;
  logic [3:0] lop;
  assign blend  = bm[0];
  assign lop_en = bm[1];
  assign dith   = bm[2] && (fmt == 3'd1 || fmt == 3'd2);
  assign df     = bm[7:5];
  assign sf     = bm[10:8];
  assign lop    = bm[15:12];

  logic [7:0]  s [4];
  logic [7:0]  d [4];
  logic [7:0]  o [4];
  logic [7:0]  fc [3];
  logic [17:0] acc;
  logic [9:0]  bv;
  logic [1:0]  dv;
  logic [7:0]  sn [4];

  assign fc[0] = fogc[23:16];
  assign fc[1] = fogc[15:8];
  assign fc[2] = fogc[7:0];

  always_comb begin
    // fog
    for (int c = 0; c < 4; c++) sn[c] = src[c*8 +: 8];
    for (int c = 0; c < 3; c++) begin
      acc   = {10'd0, sn[c]} * {9'd0, 9'd256 - f} + {10'd0, fc[c]} * {9'd0, f} + 18'd128;
      s[c]  = acc[15:8];
    end
    s[3] = sn[3];
    // dst decode
    case (fmt)
      3'd1: begin
        d[0] = {dst[23:18], dst[23:22]};
        d[1] = {dst[17:12], dst[17:16]};
        d[2] = {dst[11:6], dst[11:10]};
        d[3] = {dst[5:0], dst[5:4]};
      end
      3'd2: begin
        d[0] = {dst[15:11], dst[15:13]};
        d[1] = {dst[10:5], dst[10:9]};
        d[2] = {dst[4:0], dst[4:2]};
        d[3] = 8'hFF;
      end
      default: begin
        d[0] = dst[23:16];
        d[1] = dst[15:8];
        d[2] = dst[7:0];
        d[3] = 8'hFF;
      end
    endcase
    // blend / logic
    for (int c = 0; c < 4; c++) begin
      acc = 18'd0;
      bv  = 10'd0;
      if (blend) begin
        acc = {10'd0, s[c]} * {9'd0, bfac(sf, s[c], d[c], s[3], d[3], 1'b1)}
            + {10'd0, d[c]} * {9'd0, bfac(df, s[c], d[c], s[3], d[3], 1'b0)};
        bv  = acc[17:8];
        o[c] = bv > 10'd255 ? 8'hFF : bv[7:0];
      end else if (lop_en) o[c] = lop8(lop, s[c], d[c]);
      else o[c] = s[c];
    end
    if (ca[8]) o[3] = ca[7:0];
    // dither: bayer {0, 2, 3, 1} by (y & 1) * 2 + (x & 1)
    case ({py, px})
      2'b00: dv = 2'd0;
      2'b01: dv = 2'd2;
      2'b10: dv = 2'd3;
      default: dv = 2'd1;
    endcase
    if (dith)
      for (int c = 0; c < 3; c++)
        if (fmt == 3'd1 || c == 1) o[c] = o[c] + {6'd0, dv} - {6'd0, o[c][7:6]};
        else o[c] = o[c] + {5'd0, dv, 1'b0} - {5'd0, o[c][7:5]};
    // encode
    case (fmt)
      3'd1: nv = {o[0][7:2], o[1][7:2], o[2][7:2], o[3][7:2]};
      3'd2: nv = {8'd0, o[0][7:3], o[1][7:2], o[2][7:3]};
      default: nv = {o[0], o[1], o[2]};
    endcase
  end
endmodule
