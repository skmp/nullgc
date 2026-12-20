// crl_cp_pkg: the cp's shared functions (docs/fpga/RTL.md 6.12).
package crl_cp_pkg;
  // tile t (0 .. 339) -> {ty , tx} (pf_tile , 4.3) : ty = t / 20 as (t * 205) >> 12 (exact below 1024 / 2)
  function automatic logic [9:0] txy(input logic [8:0] t);
    logic [16:0] m;
    logic [4:0]  ty;
    m   = 17'({t, 7'd0}) + 17'({t, 6'd0}) + 17'({t, 3'd0}) + 17'({t, 2'd0}) + 17'(t);  // t * 205
    ty  = m[16:12];
    txy = {ty, 5'(t - 9'({ty, 4'd0}) - 9'({ty, 2'd0}))};
  endfunction
  // the bp address byte of state group g's word i (COMMANDS.md 5.5 , gv_*_reg of sw_gold_fmt.h) ; pads 0xFF
  function automatic logic [7:0] gaddr(input logic [1:0] g, input logic [6:0] i);
    logic [2:0] m, k;
    m = i[5:3];
    k = i[2:0];
    case (g)
      2'd0:
        case (i[4:0])
          5'd0: gaddr = 8'h43;
          5'd1: gaddr = 8'h40;
          5'd2: gaddr = 8'h41;
          5'd3: gaddr = 8'h42;
          5'd4: gaddr = 8'h44;
          5'd5: gaddr = 8'h59;
          default: gaddr = i < 7'd17 ? 8'hE8 + 8'(i - 7'd6) : 8'hFF;
        endcase
      2'd1:
        gaddr = i == 0 ? 8'h00 : i < 7'd10 ? 8'h05 + 8'(i) : i < 7'd26 ? 8'h06 + 8'(i) : i < 7'd29 ? 8'h0B + 8'(i) :
                i < 7'd37 ? 8'h0B + 8'(i) : i < 7'd69 ? 8'h9B + 8'(i) : i < 7'd77 ? 8'hB1 + 8'(i) : 8'hFF;
      2'd2: gaddr = i < 7'd16 ? 8'hE0 + 8'(k) : i < 7'd19 ? 8'hE3 + 8'(i) : 8'hFF;
      default: gaddr = k == 3'd7 ? 8'hFF : 8'h80 + {3'd0, k, 2'd0} + 8'(m[1:0]) + (m[2] ? 8'h20 : 8'h00);
    endcase
  endfunction
  // the fixed NW of op ; 17'h1FFFF : any (NOP) ; 17'h10000 : unknown
  function automatic logic [16:0] fnw(input logic [7:0] o);
    case (o)
      8'h00: fnw = 17'h1FFFF;
      8'h01, 8'h02, 8'h03, 8'h22: fnw = 17'd1;
      8'h10: fnw = 17'd8;
      8'h20: fnw = 17'd4;
      8'h21: fnw = 17'd2;
      8'h30: fnw = 17'd14;
      8'h40: fnw = 17'd0;
      default: fnw = 17'h10000;
    endcase
  endfunction
  // a ring word's decode as a header : {NW 0 , COPY w/ NW 14 , NW mismatch , unknown OP}
  function automatic logic [3:0] hdk(input logic [31:0] w);
    logic [16:0] f;
    f   = fnw(w[31:24]);
    hdk = {w[15:0] == 0, w[31:24] == 8'h30 && w[15:0] == 16'd14, f[16:15] == 2'b10 ? 1'b0 :
           !f[16] && f[15:0] != w[15:0], f == 17'h10000};
  endfunction
endpackage
