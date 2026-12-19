// crl_tex_addr_lvl: a map's state and level table from its TEX words (mdl_tex_setup, bit exact): the map fields,
// nlev, keep, and for every level below nlev its line address(es), size, blocks a row and whether it is inside ram.
// Runs when a map's words changed (crl_tex_addr_st's dirty bits), in the background: the 6 words read once, a word a
// clock (an M10K, the read registered), then a level at a time (its product a bit a clock, the adds in registered
// steps), 14 clocks a level, 11 more a map.
//
// In line units (bytes >> 5, every size and base is a multiple of 32): ram levels are chained (I4 .. RGBA8: rows
// max(bw >> l, 1) blocks apart, levels past top2 + 1 and 3 at the base) or follow each other (CI, CMPR), tmem levels
// alternate even / odd banks (RGBA8 keeps the ar / gb split). One 9 x 9 product a level (shift and add): (nby - 1) p
// for a chained level's end, nbx nby for the others' size. keep: ram, and every chained level's end (from the base) or
// every level's end fits the cache regions of IMAGE1 / IMAGE2 bits 15-17; a chained level whose address wrapped past
// 2^26 is a u32 below the base in the model, so its end is huge.
module crl_tex_addr_lvl
  import crl_tex_addr_pkg::*;
#(
  parameter int RAM_SZ = 24 * 1024 * 1024
) (
  input  logic        clk,
  input  logic        rst,
  input  logic        go,
  input  logic [4:0]  gi,
  output logic [4:0]  idx,    // the map being built
  output logic [2:0]  wa,     // its word read (MODE0, MODE1, IMAGE0 .. 3), tw a clock later
  input  logic [23:0] tw,
  output logic        busy,
  output logic        lw_v,   // a level's entry (the words are read while busy)
  output logic [3:0]  lw_l,
  output lvl_t        lw_d,
  output logic        rec_v,
  output map_t        rec_d
);
  localparam logic [21:0] RAML = 22'(RAM_SZ / 32);

  typedef enum logic [3:0] { S_IDLE, S_RD, S_PRE, S_INIT, S_L1, S_MUL, S_L2, S_L3, S_L4, S_L5, S_REC, S_WR } st_t;
  st_t st;

  // ------------------------------------------------------------------------------------------------ fields
  // the words are read once (S_RD, a word a clock) into registers
  logic [23:0] r0;           // IMAGE0
  logic [16:0] rm0;          // MODE0
  logic [15:0] rm1;          // MODE1
  logic        tm;
  logic [20:0] a0;           // ram base (lines: pa & MDL_PA_MASK >> 5)
  logic [5:0]  cec;          // IMAGE1 / IMAGE2 bits 15-17
  logic [1:0]  mip;
  logic [4:0]  ml;
  logic [9:0]  wm1, hm1;
  logic [3:0]  fmt;
  logic        wl3, hl3, two, chain;
  logic [8:0]  bw, bh;
  logic [10:0] w, h;
  assign wm1   = r0[9:0];
  assign hm1   = r0[19:10];
  assign fmt   = r0[23:20];
  assign wl3   = fmt_wl3(fmt);
  assign hl3   = fmt_hl3(fmt);
  assign two   = fmt == 4'd6;
  assign chain = !tm && fmt <= 4'd6;
  assign bw    = 9'(wm1 >> (wl3 ? 3 : 2)) + 9'd1;
  assign bh    = 9'(hm1 >> (hl3 ? 3 : 2)) + 9'd1;
  assign w     = {1'b0, wm1} + 11'd1;
  assign h     = {1'b0, hm1} + 11'd1;

  function automatic logic [3:0] ctz9(input logic [8:0] v);
    for (int i = 0; i < 9; i++)
      if (v[i]) return 4'(i);
    return 4'd9;
  endfunction
  function automatic logic [3:0] msb11(input logic [10:0] v);
    for (int i = 10; i >= 0; i--)
      if (v[i]) return 4'(i);
    return 4'd0;
  endfunction

  // init: top (log2 of the larger size), top2 (log2 of 4 x the larger lowest set bit of bw / bh), nlev; the first
  // three registered at S_PRE
  logic [3:0]  i_top, i_lwl, i_lhl, i_last;
  assign i_last = tm ? i_top : 4'd10;

  // ------------------------------------------------------------------------------------------------ the levels
  // per level, halved as l goes up: the size (chained (w - 1) >> l, others w >> l), bw >> l; the steps left of the
  // lowest set bits (a chained level's size: (lw >> l ? : 1) (lh >> l ? : 1) blocks)
  logic [3:0]  l, nlev, top2, lwc, lhc, mn;
  logic [10:0] vw, vh;
  logic [8:0]  cbw;
  logic [19:0] acc;          // ram: lines past the base (chained: the running offset; others: the sum of sizes)
  logic [14:0] ta, tb;       // tmem even / odd running
  logic [19:0] fin;          // the largest level end (lines)
  logic        huge;

  // L1: the level's size, blocks a row, the product's operands (chained (nby - 1) p, others nbx nby)
  logic [9:0]  c_wm1, c_hm1, q_wm1, q_hm1;
  logic [8:0]  c_p, c_nbx, c_nby, opa, opb, q_p, q_nbx;
  assign c_wm1 = chain ? 10'(vw) : vw != 11'd0 ? 10'(vw - 11'd1) : 10'd0;
  assign c_hm1 = chain ? 10'(vh) : vh != 11'd0 ? 10'(vh - 11'd1) : 10'd0;
  assign c_nbx = 9'(c_wm1 >> (wl3 ? 3 : 2)) + 9'd1;
  assign c_nby = 9'(c_hm1 >> (hl3 ? 3 : 2)) + 9'd1;
  assign c_p   = chain ? (cbw != 9'd0 ? cbw : 9'd1) : c_nbx;
  assign opa   = chain ? 9'(c_hm1 >> (hl3 ? 3 : 2)) : c_nbx;
  assign opb   = chain ? c_p : c_nby;

  // MUL: the product, a bit a clock (9 clocks)
  logic [8:0]  ma;
  logic [17:0] mb, prod;
  logic        sel0;

  // L2 .. L5: the size, the address and the end, inside ram (mdl_ram_ok(va, n): va <= ram && n <= ram - va)
  logic [17:0] x;            // chained: ((nby - 1) p + nbx) blocks ; others: the size (lines)
  logic [20:0] rel;
  logic [21:0] wsum, vend;
  logic [19:0] e;

  // keep: the cache regions (bits 15-17 of IMAGE1 / IMAGE2: 3 32 KB, 4 128 KB, 5 512 KB), in lines
  logic [2:0]  ce, co;
  logic [15:0] cap;
  assign ce  = cec[2:0];
  assign co  = cec[5:3];
  assign cap = (ce >= 3'd3 && ce <= 3'd5 ? 16'h0400 << (2 * (ce - 3'd3)) : 16'd0) +
               (co >= 3'd3 && co <= 3'd5 ? 16'h0400 << (2 * (co - 3'd3)) : 16'd0);

  // the level's entry, written at L5
  assign lw_v     = st == S_L5;
  assign lw_l     = l;
  assign lw_d.wm1 = q_wm1;
  assign lw_d.hm1 = q_hm1;
  assign lw_d.p   = q_p;
  assign lw_d.a   = tm ? 21'(ta) : wsum[20:0];
  assign lw_d.b   = tb;
  assign lw_d.ok  = tm || vend <= RAML;

  always_ff @(posedge clk) begin
    case (st)
      S_IDLE:
        if (go) begin
          idx <= gi;
          wa  <= '0;
          st  <= S_RD;
        end
      S_RD: begin
        // word wa - 1 arrives
        wa <= wa + 3'd1;
        case (wa)
          3'd1: rm0 <= tw[16:0];
          3'd2: rm1 <= tw[15:0];
          3'd3: r0 <= tw;
          3'd4: begin
            tm      <= tw[21];
            cec[2:0] <= tw[17:15];
            ta      <= tw[14:0];
          end
          3'd5: begin
            cec[5:3] <= tw[17:15];
            tb       <= tw[14:0];
          end
          3'd6: begin
            a0 <= tw[20:0];
            st <= S_PRE;
          end
          default: ;
        endcase
      end
      S_PRE: begin
        mip   <= rm0[6:5];
        ml    <= 5'((9'(rm1[15:8]) + 9'd15) >> 4);
        i_top <= msb11(w | h);
        i_lwl <= ctz9(bw);
        i_lhl <= ctz9(bh);
        st    <= S_INIT;
      end
      S_INIT: begin
        top2 <= chain ? 4'd2 + (i_lwl > i_lhl ? i_lwl : i_lhl) : i_top;
        nlev <= mip != 2'd0 ? (ml < 5'(i_last) ? 4'(ml) : i_last) + 4'd1 : 4'd1;
        lwc  <= i_lwl;
        lhc  <= i_lhl;
        vw   <= chain ? {1'b0, wm1} : w;
        vh   <= chain ? {1'b0, hm1} : h;
        cbw  <= bw;
        acc  <= '0;
        fin  <= '0;
        huge <= 1'b0;
        l    <= '0;
        st   <= S_L1;
      end
      S_L1: begin
        q_wm1 <= c_wm1;
        q_hm1 <= c_hm1;
        q_p   <= c_p;
        q_nbx <= c_nbx;
        ma    <= opa;
        mb    <= 18'(opb);
        prod  <= '0;
        mn    <= 4'd9;
        sel0  <= l > top2 + 4'd1 && l > 4'd3;
        st    <= S_MUL;
      end
      S_MUL: begin
        if (ma[0]) prod <= prod + mb;
        ma <= ma >> 1;
        mb <= mb << 1;
        mn <= mn - 4'd1;
        if (mn == 4'd1) st <= S_L2;
      end
      S_L2: begin
        x   <= (chain ? 18'(prod + 18'(q_nbx)) : prod) << two;
        rel <= sel0 ? 21'd0 : 21'(acc);
        st  <= S_L3;
      end
      S_L3: begin
        wsum <= {1'b0, a0} + {1'b0, rel};
        e    <= 20'(rel) + 20'(x);
        st   <= S_L4;
      end
      S_L4: begin
        vend <= {1'b0, wsum[20:0]} + 22'(x);
        if (!tm) begin
          if (e > fin) fin <= e;
          // chained: a level whose address went past 2^26 is below the base (u32): its end is huge
          huge <= huge || (chain && wsum[21] && !sel0);
          acc  <= acc + (chain ? 20'd1 << (5'(lwc) + 5'(lhc) + 5'(two)) : 20'(x));
        end
        st <= S_L5;
      end
      S_L5: begin
        if (tm) begin
          ta <= two ? ta + 15'(prod) : tb;
          tb <= two ? tb + 15'(prod) : ta + 15'(prod);
        end
        vw  <= vw >> 1;
        vh  <= vh >> 1;
        cbw <= cbw >> 1;
        lwc <= lwc != 4'd0 ? lwc - 4'd1 : 4'd0;
        lhc <= lhc != 4'd0 ? lhc - 4'd1 : 4'd0;
        l   <= l + 4'd1;
        st  <= l + 4'd1 == nlev ? S_REC : S_L1;
      end
      // the record, written at S_WR
      S_REC:   st <= S_WR;
      default: st <= S_IDLE;
    endcase
    if (rst) st <= S_IDLE;
  end
  assign busy  = st != S_IDLE;
  assign rec_v = st == S_WR;

  // the map record (written with rec_v): the fields as mdl_tex_setup decodes them
  always_ff @(posedge clk)
    if (st == S_REC) begin
      rec_d.ws     <= rm0[1:0];
      rec_d.wt     <= rm0[3:2];
      rec_d.mag    <= rm0[4];
      rec_d.min    <= rm0[7:5];
      rec_d.diag   <= rm0[8];
      rec_d.bias   <= rm0[16:9];
      rec_d.minlod <= rm1[7:0];
      rec_d.maxlod <= rm1[15:8];
      rec_d.fmt    <= fmt;
      rec_d.tm     <= tm;
      rec_d.nlev   <= nlev;
      rec_d.keep   <= !tm && !huge && fin <= 20'(cap);
      rec_d.ok     <= fmt_ok(fmt);
    end
endmodule
