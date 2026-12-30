// crl_copy_walk: the copy's grid walk and pixel pipe (docs/fpga/RTL.md 6.11; mdl_copy.cpp ring_walk, filt, gamma,
// rgb_yuv, xfb_row, tex_c). The source grid in the model's ring order: strips of 16 grid columns left to right, each
// top to bottom in 16-row tiles, ring tile (g nty + ty) & 1. An item is PX grid pixels of a pair (PX 2: the pair,
// PX 1: its even then its odd pixel); a row is its pairs 1-8 after pair 0 (XFB, strips after the first: the pixel
// before the strip, for the chroma's left). Stages, all moved by one enable (adv), bubbles where a row waits for its
// source rows:
//   S0  the walker: row decision (the fetcher's slots), pair, lane; the row file read (3 taps, async)
//   S1  the 3 taps' EFB words
//   S2  mdl_efb_dec of the taps (z copies: the z word as RGB8), the filter's 3 x 3 products as nibble tables (MLAB,
//       a * w for a 0..15, written by the top per copy): lo, hi
//   S3  lo + 16 hi cut to 15 bits, >> 6, 255
//   S4  gamma (crl_copy_gam: 3 PX lookups an item, a clock each plus one, when on; else a clock)
//   S5  y u v (XFB; texture w/ intensity), the ring read for the item
//   S6  XFB chroma (left + 2 even + odd) >> 2, a grid pixel outside the rect takes the ring's; the ring and line
//       buffer writes as the item leaves
// After a texture tile the pipe drains and the texture engine reads the tile from the ring; after an XFB strip the
// line engine finishes the strip's lines. No polly2 source (polly2 has no copy unit).
module crl_copy_walk
  import crl_copy_pkg::*;
#(
  parameter int PX = 1
) (
  input  logic              clk,
  input  logic              rst,
  input  cfg_t              cfg,
  input  logic              go,        // a pulse: walk the grid
  output logic              done,      // the walk is over (held until go)
  // row decisions from the fetcher: slots of the taps p c n and the stale line, loads they need
  input  logic              dq_v,
  input  logic [15:0]       dq_d,      // {need lseq 8, ss, sn, sc, sp}
  output logic              dq_pop,    // with dq_v: the head is taken this clock
  input  logic [7:0]        rf_lseq,   // loads written in the row file
  output logic [7:0]        w_dseq,    // decisions read
  output logic [7:0]        w_tile,    // tiles done (the fetcher's gate in stg mode)
  output logic [2:0][5:0]   rf_a,      // the row file's read ports: {slot, pair}
  input  logic [2:0][47:0]  rf_d,
  // filter tables
  input  logic              tw_we,
  input  logic [3:0]        tw_a,
  input  logic [11:0]       tw_p,
  input  logic [11:0]       tw_c,
  input  logic [11:0]       tw_n,
  // the ring: a pair a clock, even and odd banks
  output logic              rg_re,
  output logic [7:0]        rg_ra,
  input  logic [31:0]       rg_rde,
  input  logic [31:0]       rg_rdo,
  output logic [1:0]        rg_we,
  output logic [7:0]        rg_wa,
  output logic [63:0]       rg_wd,
  // XFB line buffer and the line engine
  output logic              lb_we,
  output logic [4:0]        lb_wa,
  output logic [31:0]       lb_wd,
  output logic [10:0]       lb_rows,   // rows of this strip in the line buffer
  input  logic [11:0]       le4,       // the line engine's first line + 4 (a row slot below it is free)
  output logic              ls_v,      // a pulse: strip ls_g starts
  output logic [5:0]        ls_g,
  input  logic              ls_done,   // the line engine finished strip ls_g
  // texture engine
  output logic              tt_v,      // a pulse: tile (tt_g, tt_ty) is in the ring (tt_par)
  output logic [5:0]        tt_g,
  output logic [6:0]        tt_ty,
  output logic              tt_par,
  input  logic              tt_done
);
  localparam int L = PX;

  // ---- S0: the walker
  typedef enum logic [2:0] {W_IDLE, W_ROW, W_DRAIN, W_TEX, W_STRIP, W_DONE} ws_t;
  ws_t         ws;
  logic [5:0]  g;
  logic [10:0] i;
  logic [3:0]  m;
  logic        hh, par;
  logic [1:0]  sp, sc, sn, ss;
  logic        rcmp;          // the row is filtered (its decision latched)
  logic        rlat;          // the row's decision is latched
  logic        adv, hold, empty;

  logic [10:0] g16, rem;
  logic [3:0]  np;            // pairs in this strip
  logic        scmp, cmp, pre, last_item, row_end, tile_end, rdy;
  logic [3:0]  m0;
  logic [7:0]  need;          // the row's loads
  always_comb begin
    g16      = {g, 4'd0} + 11'd0;
    rem      = cfg.gw - g16;
    np       = rem >= 11'd16 ? 4'd8 : rem[4:1];
    scmp     = g16 < cfg.cw;
    cmp      = scmp && i < cfg.h;
    pre      = cfg.xfb && g != 6'd0 && cmp;
    m0       = pre ? 4'd0 : 4'd1;
    last_item = m == np && (L == 2 || hh);
    row_end  = last_item;
    tile_end = i[3:0] == 4'hf || i == cfg.gh - 11'd1;
    // a filtered row waits for its decision and its loads
    rdy      = !cmp || (rlat && $signed(rf_lseq - need) >= 0);
  end

  // the item (S0 -> S1)
  logic [10:0] x0g;           // grid x of the pair's even pixel
  logic [1:0]  ir;
  // the stale line's lanes (filt's sn rule): tap n from line sl at x + 4 (pair + 2), on pairs 1, 3, 5 of the last row.
  // Of the strip and of the row, registered (the pair's sum and the compare were in the row file's address): the strip
  // holds for 2 rows before its last one (sn: the last tile has 2 at least), a row for 2 clocks (2 pairs at least)
  logic [2:0]  sq;            // pairs 1, 3, 5 of this strip
  logic        ln_n, ln_r;    // the next row is the last one, this one is
  logic        stl;
  always_ff @(posedge clk) begin
    for (int k = 0; k < 3; k++)
      sq[k] <= cfg.sn && g16 + 11'(4 * k + 5) < cfg.cw &&
               (k != 0 || cfg.n != 4'd8 || cfg.xfb || cfg.ts == 11'd0 || (cfg.ts == 11'd16 && g == 6'd0));
    ln_n <= i + 11'd1 == cfg.hsz;
    if (ws != W_ROW) ln_r <= 1'b0;
    else if (adv && issue && row_end) ln_r <= ln_n;
  end
  always_comb begin
    x0g = g16 + {6'd0, m - 4'd1, 1'b0};
    for (int k = 0; k < 2; k++)
      ir[k] = m != 4'd0 && (x0g + 11'(k)) < cfg.w && i < cfg.h && !(cfg.oxv && g == 6'd0 && (x0g[3:0] + 4'(k)) == cfg.ox);
    stl = ln_r && ((m == 4'd1 && sq[0]) || (m == 4'd3 && sq[1]) || (m == 4'd5 && sq[2]));
    rf_a[0] = {sp, m};
    rf_a[1] = {sc, m};
    rf_a[2] = stl ? {ss, m + 4'd2} : {sn, m};
  end

  // the next row's first pair (pair 0 only in a filtered XFB row of a strip after the first)
  logic [3:0] m_nr, m_ns;      // the next row of this strip, the first row of the next strip
  logic       last_strip;
  always_comb begin
    m_nr       = (cfg.xfb && g != 6'd0 && scmp && i + 11'd1 < cfg.h) ? 4'd0 : 4'd1;
    m_ns       = (cfg.xfb && g16 + 11'd16 < cfg.cw) ? 4'd0 : 4'd1;
    last_strip = g16 + 11'd16 >= cfg.gw;
  end

  // decisions: latched for the row that needs one; at a row's end for the next row when it is there
  logic issue, lat_now, lat_end, nxt_cmp;
  always_comb begin
    issue   = ws == W_ROW && rdy;
    nxt_cmp = scmp && !tile_end && i + 11'd1 < cfg.h;
    lat_end = adv && issue && row_end && nxt_cmp && dq_v;
    lat_now = ws == W_ROW && cmp && !rlat && dq_v;
    dq_pop  = lat_now || lat_end;
  end

  always_ff @(posedge clk) begin
    if (rst) begin
      ws     <= W_IDLE;
      done   <= 1'b0;
      w_dseq <= '0;
      w_tile <= '0;
      rlat   <= 1'b0;
      ls_v   <= 1'b0;
      tt_v   <= 1'b0;
    end else begin
      ls_v <= 1'b0;
      tt_v <= 1'b0;
      if (dq_pop) {need, ss, sn, sc, sp} <= dq_d;
      if (lat_now) rlat <= 1'b1;
      case (ws)
        W_IDLE, W_DONE:
          if (go) begin
            ws     <= W_ROW;
            done   <= 1'b0;
            w_dseq <= '0;
            w_tile <= '0;
            rlat   <= 1'b0;
            g    <= '0;
            i    <= '0;
            par  <= 1'b0;
            m    <= 4'd1;
            hh   <= 1'b0;
            ls_v <= cfg.xfb;
            ls_g <= '0;
          end
        W_ROW:
          if (adv && issue) begin
            if (row_end) begin
              if (cmp) w_dseq <= w_dseq + 8'd1;
              rlat <= lat_end;
              hh   <= 1'b0;
              if (!tile_end) begin
                i <= i + 11'd1;
                m <= m_nr;
              end else if (cfg.xfb && i != cfg.gh - 11'd1) begin
                // an XFB tile: the next ring tile, no drain
                w_tile <= w_tile + 8'd1;
                par    <= !par;
                i      <= i + 11'd1;
                m      <= m_nr;
              end else ws <= cfg.xfb ? W_STRIP : W_DRAIN;
            end else if (L == 1 && !hh) hh <= 1'b1;
            else begin
              m  <= m + 4'd1;
              hh <= 1'b0;
            end
          end
        W_DRAIN:
          if (empty) begin
            ws     <= W_TEX;
            tt_v   <= 1'b1;
            tt_g   <= g;
            tt_ty  <= i[10:4];
            tt_par <= par;
          end
        W_TEX:
          if (tt_done) begin
            w_tile <= w_tile + 8'd1;
            par    <= !par;
            ws     <= W_ROW;
            if (i != cfg.gh - 11'd1) begin
              i <= i + 11'd1;
              m <= m_nr;
            end else if (last_strip) begin
              ws   <= W_DONE;
              done <= 1'b1;
            end else begin
              g <= g + 6'd1;
              i <= '0;
              m <= m_ns;
            end
          end
        W_STRIP:
          // the strip's rows in the line buffer and the ring, its lines out
          if (ls_done && empty) begin
            w_tile <= w_tile + 8'd1;
            par    <= !par;
            if (last_strip) begin
              ws   <= W_DONE;
              done <= 1'b1;
            end else begin
              ws   <= W_ROW;
              g    <= g + 6'd1;
              i    <= '0;
              m    <= m_ns;
              ls_v <= 1'b1;
              ls_g <= g + 6'd1;
            end
          end
        default: ws <= W_IDLE;
      endcase
    end
  end

  // ---- S1: the taps' words
  typedef struct packed {
    logic        pre, cmp, first, last, cpl;
    logic [3:0]  m;
    logic [10:0] row;
    logic [7:0]  ra;
    logic [1:0]  ir;
  } it_t;
  it_t s0_it;
  always_comb begin
    s0_it.pre   = m == 4'd0;
    s0_it.cmp   = cmp;
    s0_it.first = m == 4'd1 && g == 6'd0;
    s0_it.last  = m == np;
    s0_it.cpl   = L == 2 || hh;
    s0_it.m     = m;
    s0_it.row   = i;
    s0_it.ra    = {par, i[3:0], m[2:0] - 3'd1};
    s0_it.ir    = ir;
  end

  logic        v1, v2, v3, v4, v5, v6;
  it_t         it1, it2, it3, it4, it5, it6;
  logic [L-1:0][2:0][23:0] t1;      // taps p c n per lane, the EFB words (decoded in S1: the tables' address is
                                    // logic, not a register yosys would move behind their read)
  logic [L-1:0][7:0]       a2, a3, a4, a5;

  logic [L-1:0][2:0][23:0] raw, dec;
  logic [L-1:0][7:0]       deca;
  always_comb
    for (int l = 0; l < L; l++)
      for (int t = 0; t < 3; t++) begin
        logic [31:0] d;
        raw[l][t] = (L == 2 ? l == 1 : hh) ? rf_d[t][47:24] : rf_d[t][23:0];
        d = efb_dec(cfg.fmt, t1[l][t]);
        dec[l][t] = d[23:0];
        if (t == 1) deca[l] = d[31:24];
      end

  // ---- S2: decode, nibble tables
  // a table copy a read port (crl_copy_ar, MLAB): tap t, lane l, channel c, nibble h
  logic [11:0] tq [18 * L];          // ((l 3 + c) 2 + h) 3 + t (flat: sv2v mistranslates a 4-d packed slice)
  genvar gv_l, gv_c, gv_h, gv_t;
  generate
  for (gv_l = 0; gv_l < L; gv_l++) begin : g_tl
    for (gv_c = 0; gv_c < 3; gv_c++) begin : g_tc
      for (gv_h = 0; gv_h < 2; gv_h++) begin : g_th
        for (gv_t = 0; gv_t < 3; gv_t++) begin : g_tt
          crl_copy_ar #(.W(12), .D(16)) u_t (.clk(clk), .we(tw_we), .wa(tw_a), .wd(gv_t == 0 ? tw_p : gv_t == 1 ? tw_c : tw_n),
            .ra(dec[gv_l][gv_t][8 * gv_c + 4 * gv_h +: 4]), .rd(tq[((gv_l * 3 + gv_c) * 2 + gv_h) * 3 + gv_t]));
        end
      end
    end
  end
  endgenerate

  logic [L-1:0][2:0][13:0] lo2, hi2;
  logic [L-1:0][2:0][13:0] lo_n, hi_n;
  always_comb
    for (int l = 0; l < L; l++)
      for (int c = 0; c < 3; c++) begin
        lo_n[l][c] = 14'(tq[(l * 3 + c) * 6]) + 14'(tq[(l * 3 + c) * 6 + 1]) + 14'(tq[(l * 3 + c) * 6 + 2]);
        hi_n[l][c] = 14'(tq[(l * 3 + c) * 6 + 3]) + 14'(tq[(l * 3 + c) * 6 + 4]) + 14'(tq[(l * 3 + c) * 6 + 5]);
      end

  // ---- S3: the sum cut to 15 bits, >> 6, 255
  logic [L-1:0][23:0] f3;
  logic [L-1:0][23:0] f_n;
  always_comb
    for (int l = 0; l < L; l++)
      for (int c = 0; c < 3; c++) begin
        logic [14:0] s;
        s = 15'(lo2[l][c]) + {hi2[l][c][10:0], 4'd0};
        f_n[l][8 * c +: 8] = s[14] ? 8'hff : s[13:6];
      end

  // ---- S4: gamma, 3 L lookups (a clock each, the data a clock later)
  localparam int NL = 3 * L;
  logic [3:0]  gc;
  logic [7:0]  gres [NL];
  logic        gbusy, ghold;
  logic [7:0]  grd;
  logic [7:0]  gv;
  always_comb begin
    gbusy = v3 && it3.cmp && cfg.gam;
    ghold = gbusy && gc != 4'(NL);
    gv    = '0;
    for (int k = 0; k < NL; k++)
      if (gc == 4'(k)) gv = f3[k / 3][8 * (k % 3) +: 8];
  end
  crl_copy_gam u_gam (.clk(clk), .re(gbusy && gc != 4'(NL)), .ra({cfg.g22, gv}), .rd(grd));
  always_ff @(posedge clk) begin
    if (rst) gc <= '0;
    else if (adv) gc <= '0;
    else if (gbusy && gc != 4'(NL)) gc <= gc + 4'd1;
    if (gbusy && gc != 4'd0)
      for (int k = 0; k < NL; k++)
        if (gc == 4'(k + 1)) gres[k] <= grd;
  end
  logic [L-1:0][23:0] f4, g_n;
  always_comb
    for (int l = 0; l < L; l++)
      for (int c = 0; c < 3; c++)
        if (!cfg.gam) g_n[l][8 * c +: 8] = f3[l][8 * c +: 8];
        else if (3 * l + c == NL - 1) g_n[l][8 * c +: 8] = grd;
        else g_n[l][8 * c +: 8] = gres[3 * l + c];

  // ---- S5: y u v
  logic [L-1:0][23:0] y5, y_n;
  always_comb
    for (int l = 0; l < L; l++)
      y_n[l] = (cfg.xfb || cfg.inten) ? rgb_yuv(f4[l]) : f4[l];

  // ---- S6: compose
  logic [23:0] ev;            // PX 1: the even pixel's y u v and alpha
  logic [7:0]  eva;
  logic [15:0] lft;           // the chroma's left (u v)
  logic [1:0][31:0] gd6, gd_n;
  always_comb begin
    logic [23:0] e, o;
    logic [7:0]  ea, oa;
    logic [15:0] lf;
    logic [9:0]  cu, cv;
    logic [1:0][31:0] c;
    e  = L == 2 ? y5[0] : ev;
    ea = L == 2 ? a5[0] : eva;
    o  = y5[L - 1];
    oa = a5[L - 1];
    lf = it5.first ? e[23:8] : lft;
    cu = 10'(lf[7:0]) + {1'b0, e[15:8], 1'b0} + 10'(o[15:8]);
    cv = 10'(lf[15:8]) + {1'b0, e[23:16], 1'b0} + 10'(o[23:16]);
    if (cfg.xfb) begin
      c[0] = {ea, cv[9:2], cu[9:2], e[7:0]};
      c[1] = {oa, 16'd0, o[7:0]};
    end else begin
      c[0] = {ea, e};
      c[1] = {oa, o};
    end
    gd_n[0] = it5.ir[0] ? c[0] : rg_rde;
    gd_n[1] = it5.ir[1] ? c[1] : rg_rdo;
  end

  // the line buffer: a row slot (row & 3) has to be free of the line engine's lines
  logic lbw;
  assign lbw   = v6 && it6.cpl && !it6.pre && cfg.xfb;
  assign hold  = ghold || (lbw && {1'b0, it6.row} >= le4);
  assign adv   = !hold;
  assign empty = !v1 && !v2 && !v3 && !v4 && !v5 && !v6;

  assign rg_re = adv;
  assign rg_ra = it4.ra;
  assign rg_we = (adv && v6 && it6.cpl && !it6.pre) ? it6.ir : 2'b00;
  assign rg_wa = it6.ra;
  assign rg_wd = {gd6[1], gd6[0]};
  assign lb_we = adv && lbw;
  assign lb_wa = {it6.row[1:0], it6.m[2:0] - 3'd1};
  assign lb_wd = {gd6[0][23:16], gd6[1][7:0], gd6[0][15:8], gd6[0][7:0]};

  always_ff @(posedge clk) begin
    if (rst) begin
      {v1, v2, v3, v4, v5, v6} <= '0;
      lb_rows <= '0;
    end else begin
      if (ls_v) lb_rows <= '0;
      if (adv) begin
        v1 <= issue;
        v2 <= v1;
        v3 <= v2;
        v4 <= v3;
        v5 <= v4;
        v6 <= v5 && it5.cpl;
        if (lbw && it6.last) lb_rows <= it6.row + 11'd1;
      end
    end
  end

`ifndef SYNTHESIS
  // the stale line's lanes from the item itself
  logic stl_c;
  assign stl_c = cfg.sn && i == cfg.hsz && (m == 4'd1 || m == 4'd3 || m == 4'd5) && (x0g + 11'd5) < cfg.cw &&
                 (cfg.n != 4'd8 || m >= 4'd2 || cfg.xfb || cfg.ts == 11'd0 || (cfg.ts == 11'd16 && g == 6'd0));
  always_ff @(posedge clk)
    if (!rst && adv && issue && stl != stl_c) $error("crl_copy_walk: the stale line's lane of pair %0d", m);
  logic trc;
  initial trc = $test$plusargs("trace");
  always_ff @(posedge clk)
    if (trc && adv && issue)
      $display("walk: issue g %0d i %0d m %0d hh %0d a %0d %0d %0d d %012x %012x %012x seq %0d need %0d", g, i, m, hh,
               rf_a[0], rf_a[1], rf_a[2], rf_d[0], rf_d[1], rf_d[2], rf_lseq, need);
  always_ff @(posedge clk)
    if (trc && |rg_we)
      $display("walk: ring %0d.%0d.%0d %b %08x %08x", it6.ra[7], it6.ra[6:3], it6.ra[2:0], rg_we, gd6[0], gd6[1]);
`endif

  always_ff @(posedge clk)
    if (adv) begin
      it1 <= s0_it;
      t1  <= raw;
      it2 <= it1;
      lo2 <= lo_n;
      hi2 <= hi_n;
      a2  <= deca;
      it3 <= it2;
      f3  <= f_n;
      a3  <= a2;
      it4 <= it3;
      f4  <= g_n;
      a4  <= a3;
      it5 <= it4;
      y5  <= y_n;
      a5  <= a4;
      it6 <= it5;
      gd6 <= gd_n;
      if (v5) begin
        if (L == 1 && !it5.cpl) begin
          ev  <= y5[0];
          eva <= a5[0];
        end
        if (it5.cpl) lft <= y5[L - 1][23:8];
      end
    end
endmodule
