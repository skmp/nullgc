// crl_pe4_pkg: the pixel functions of the r0 pe (crl_pe4), one pixel channel each, the bits of the C model's
// mdl_pe_px / mdl_efb_dec / mdl_efb_enc (fpga/model/mdl_tsp.cpp) and crl_pe.sv, split the way crl_pe4's stages use
// them.
package crl_pe4_pkg;
  // the depth compare (mdl_ztest)
  function automatic logic ztest(input logic [2:0] fn, input logic [23:0] z, input logic [23:0] o);
    case (fn)
      3'd0: return 1'b0;
      3'd1: return z < o;
      3'd2: return z == o;
      3'd3: return z <= o;
      3'd4: return z > o;
      3'd5: return z != o;
      3'd6: return z >= o;
      default: return 1'b1;
    endcase
  endfunction

  // the tile buffer word -> r, g, b, a (mdl_efb_dec; alpha 255 without one)
  function automatic logic [31:0] dec(input logic [2:0] fmt, input logic [23:0] w);
    case (fmt)
      3'd1: return {w[5:0], w[5:4], w[11:6], w[11:10], w[17:12], w[17:16], w[23:18], w[23:22]};
      3'd2: return {8'hFF, w[4:0], w[4:2], w[10:5], w[10:9], w[15:11], w[15:13]};
      default: return {8'hFF, w[7:0], w[15:8], w[23:16]};
    endcase
  endfunction

  // r, g, b, a -> the tile buffer word (mdl_efb_enc)
  function automatic logic [23:0] enc(input logic [2:0] fmt, input logic [31:0] o);
    case (fmt)
      3'd1: return {o[7:2], o[15:10], o[23:18], o[31:26]};
      3'd2: return {8'd0, o[7:3], o[15:10], o[23:19]};
      default: return {o[7:0], o[15:8], o[23:16]};
    endcase
  endfunction

  // a blend factor 0..256: 0, 1, the other colour, src alpha, dst alpha, each inverted by 255 - v, then v + (v >> 7)
  // (the model's bfac and bmul); oc the other colour's channel. Factor 1 is v 0 and bit 8 alone set: a mux of the 9 bits
  // after the sum would be a level more in front of the product's input registers
  function automatic logic [8:0] bfac(input logic [2:0] fs, input logic [7:0] oc, input logic [7:0] sa,
                                      input logic [7:0] da);
    logic [7:0] v;
    logic [8:0] f;
    case (fs)
      3'd0, 3'd1: v = 8'd0;
      3'd2: v = oc;
      3'd3: v = ~oc;
      3'd4: v = sa;
      3'd5: v = ~sa;
      3'd6: v = da;
      default: v = ~da;
    endcase
    f = {1'b0, v} + {8'd0, v[7]};
    return {f[8] || fs == 3'd1, f[7:0]};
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
endpackage
