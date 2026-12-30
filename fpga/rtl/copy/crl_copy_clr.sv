// crl_copy_clr: the clear after a copy (BP_COPY bit 11; docs/fpga/RTL.md 6.11, COMMANDS.md 9.2; mdl_copy.cpp
// copy_clear). The rect from x & ~1, a multiple of 4 wide; an odd height clears in 16-row tiles w/ the last tile's last
// 1 or 2 (bottom clamp) quad rows every other pixel pair, an odd y w/ an even height its first and last rows so.
// A tile wholly inside w/ z not written (or z function always) merges into its state over ts_* (CVAL / CMASK under
// the write mask, ZPEND / ZVAL); any other tile it touches is flushed (fl_*, when pending) and its cleared pixels are
// written in DDR3 a row at a time, a beat a write: colour (w & ~wm) | (cv & wm) (read first when wm is not all ones),
// z the clear's z where mdl_ztest passes (read first). Beats go out as groups through the line writer (n 1).
module crl_copy_clr
  import crl_copy_pkg::*;
(
  input  logic         clk,
  input  logic         rst,
  input  logic         go,
  output logic         done,       // held until go
  input  logic [9:0]   sx, sy,     // BP_COPY_SRC
  input  logic [9:0]   wsz, hsz,   // BP_COPY_SIZE
  input  logic         cb,
  input  logic [15:0]  ar, gb,     // BP_CLEAR_AR, BP_CLEAR_GB
  input  logic [23:0]  zv,         // BP_CLEAR_Z
  input  logic [2:0]   fmt,
  input  logic [1:0]   bl,         // BP_BLEND bits 3, 4
  input  logic [4:0]   zm,         // BP_ZMODE
  output logic         ts_re,
  output logic [8:0]   ts_t,
  input  logic [73:0]  ts_rd,
  output logic         ts_we,
  output logic [8:0]   ts_wt,
  output logic [73:0]  ts_wd,
  output logic         fl_v,
  input  logic         fl_rdy,
  output logic [8:0]   fl_t,
  input  logic         fl_done,
  output logic         rq_v,
  output logic [21:0]  rq_a,       // EFB offset
  output logic [5:0]   rq_n,
  input  logic         rq_ack,
  input  logic         fq_v,
  input  logic [127:0] fq_d,
  output logic         fq_pop,
  output logic         g_v,
  output logic [31:0]  g_d,
  output logic         g_last,
  output logic [21:0]  g_a,
  output logic [15:0]  g_be,
  input  logic         g_rdy
);
  // the clear's values
  logic [23:0] cv, wm;
  logic [2:0]  zfn;
  logic        zw;
  always_comb begin
    logic [7:0] r, g, b, a;
    r = ar[7:0];
    g = gb[15:8];
    b = gb[7:0];
    a = ar[15:8];
    case (fmt)
      3'd1: cv = {r[7:2], g[7:2], b[7:2], a[7:2]};
      3'd2: cv = {8'd0, r[7:3], g[7:2], b[7:3]};
      default: cv = {r, g, b};
    endcase
    wm  = (bl[0] ? (fmt == 3'd1 ? 24'hffffc0 : fmt == 3'd2 ? 24'h00ffff : 24'hffffff) : 24'd0) |
          (bl[1] && fmt == 3'd1 ? 24'h00003f : 24'd0);
    zfn = zm[3:1];
    zw  = zm[0] && zm[4] && zfn != 3'd0;
  end

  // the shapes (13 bits signed): rows [y0, y1], whole rows [yb, yf), the pair parity of the others. Registered in steps
  // from the copy's words, which stand long before go: the rows from sy (the height's), the sums, y1's clamp
  logic signed [12:0] y0, y1, yb, yf;
  logic [10:0] x0, x1;
  logic        par;
  logic signed [12:0] o0, o1, of, t1;  // y0, y1, yf from sy; y1 before the clamp
  logic               ob, pn;
  always_ff @(posedge clk) begin
    logic signed [12:0] h1, t;
    logic [3:0]         n, nk;
    logic               s16;
    h1  = 13'(hsz);
    s16 = hsz[9:4] == 6'd0;          // 16 rows at most
    // yb = sy, yf = sy + h, y1 = sy + h - 1
    ob <= 1'b0;
    o0 <= 13'sd0;
    of <= h1 + 13'sd1;
    o1 <= h1;
    pn <= 1'b0;
    if (!hsz[0]) begin
      // an odd height: the last 16 row tile's quad rows but the last (cb: 2), a row past the rect
      n  = 4'(hsz[3:1]) + 4'd1;
      nk = n > 4'(cb) + 4'd1 ? n - 4'(cb) - 4'd1 : 4'd0;
      of <= 13'({hsz[9:4], nk[2:0], 1'b0});
      o1 <= h1 + 13'sd1;
      pn <= n[0] ^ cb;
    end else if (sy[0]) begin
      ob <= 1'b1;
      of <= h1 - (s16 && cb ? 13'sd2 : 13'sd0);
      o1 <= h1 + (s16 && !cb ? 13'sd1 : -13'sd1);
      o0 <= hsz == 10'd1 && cb ? -13'sd1 : 13'sd1;
      pn <= hsz[1] ^ 1'b1 ^ cb;
    end
    x0  <= {1'b0, sx[9:1], 1'b0};
    t   = 13'({sx[9:1], 1'b0}) + 13'(wsz | 10'd3);
    x1  <= t > 13'sd639 ? 11'd639 : 11'(t);
    y0  <= 13'(sy) + o0;
    yb  <= 13'(sy) + 13'(ob);
    yf  <= 13'(sy) + of;
    par <= pn;
    t1  <= 13'(sy) + o1;
    y1  <= t1 < 0 ? 13'sd0 : t1 > 13'sd527 ? 13'sd527 : t1;
  end

  typedef enum logic [3:0] {C_IDLE, C_SET, C_TILE, C_TSW, C_DEC, C_FL, C_FLW, C_ROW, C_RD, C_BW, C_BEAT, C_GRP, C_NXT}
    cs_t;
  cs_t         st;
  logic [4:0]  tx, ty, tx0, tx1, ty1;
  logic [8:0]  t;
  logic [1:0]  tsc;
  logic [73:0] s;
  logic signed [12:0] y, iy1;
  logic [10:0] ix0, ix1;
  logic        zp;                 // the z pass of the row
  logic [2:0]  b, bl0, bl1;        // beats of the row
  logic [1:0]  q;
  logic [3:0]  qq;
  logic [3:0]  cov, cov_r;          // the beat's covered pixels, registered (C_BW)
  logic [21:0] ba;
  logic        rdr;                // the pass reads
  logic        whole;
  logic signed [12:0] bx0, by0, by1;
  always_comb begin
    bx0   = 13'({tx, 5'd0});
    by0   = 13'({ty, 5'd0});
    by1   = by0 + 13'sd31 > 13'sd527 ? 13'sd527 : by0 + 13'sd31;
    whole = 13'(x0) <= bx0 && 13'(x1) >= bx0 + 13'sd31 && yb <= by0 && yf > by1 && (!zw || zfn == 3'd7);
    t     = {ty, 4'd0} + {2'd0, ty, 2'd0} + 9'(tx);
    ba    = {zp, t, y[4:0], b, 4'd0};
    rdr   = zp || wm != 24'hffffff;
    // the beat's covered pixels
    for (int k = 0; k < 4; k++) begin
      logic [10:0] x;
      x = {1'b0, tx, b, 2'(k)};
      cov[k] = x >= ix0 && x <= ix1 && !((y < yb || y >= yf) && (x[1] ^ x0[1]) != par);
    end
  end

  // a word of the beat (taken from the FIFO into bw), modified
  logic [3:0][23:0] bw;
  logic [23:0] w, nw;
  logic        wok;
  always_comb begin
    w   = bw[q];
    if (zp) begin
      wok = cov_r[q] && ztest(zfn, zv, w);
      nw  = wok ? zv : w;
    end else begin
      wok = cov_r[q];
      nw  = (w & ~wm) | (cv & wm);
    end
  end
  logic [3:0] be4;                 // the beat's written words

  assign fq_pop = rdr && st == C_BEAT && fq_v;

  always_ff @(posedge clk)
    cov_r <= cov;

  always_ff @(posedge clk) begin
    if (rst) begin
      st    <= C_IDLE;
      done  <= 1'b0;
      ts_re <= 1'b0;
      ts_we <= 1'b0;
      fl_v  <= 1'b0;
      rq_v  <= 1'b0;
      g_v   <= 1'b0;
    end else begin
      ts_re <= 1'b0;
      ts_we <= 1'b0;
      if (g_v && g_rdy) g_v <= 1'b0;
      case (st)
        C_IDLE:
          if (go) begin
            st   <= C_SET;
            done <= 1'b0;
          end
        C_SET:
          if (x0 >= 11'd640 || y0 >= 13'sd528) begin
            st   <= C_IDLE;
            done <= 1'b1;
          end else begin
            tx0 <= x0[9:5];
            tx1 <= x1[9:5];
            tx  <= x0[9:5];
            ty  <= y0[9:5];
            ty1 <= y1[9:5];
            st  <= C_TILE;
          end
        C_TILE: begin
          ts_re <= 1'b1;
          ts_t  <= t;
          tsc   <= '0;
          st    <= C_TSW;
        end
        C_TSW: begin
          tsc <= tsc + 2'd1;
          if (tsc == 2'd2) begin
            s  <= ts_rd;
            st <= C_DEC;
          end
        end
        C_DEC:
          if (whole) begin
            logic [73:0] n;
            n = s;
            if (wm != 24'd0) begin
              if (!s[0]) n[49:2] = '0;
              n[49:26] = (n[49:26] & ~wm) | (cv & wm);
              n[25:2]  = n[25:2] | wm;
              n[0]     = 1'b1;
            end
            if (zw) begin
              n[1]     = 1'b1;
              n[73:50] = zv;
            end
            ts_we <= 1'b1;
            ts_wt <= t;
            ts_wd <= n;
            st    <= C_NXT;
          end else begin
            ix0 <= x0 > 11'({tx, 5'd0}) ? x0 : 11'({tx, 5'd0});
            ix1 <= x1 < 11'({tx, 5'd0}) + 11'd31 ? x1 : 11'({tx, 5'd0}) + 11'd31;
            y   <= y0 > by0 ? y0 : by0;
            iy1 <= y1 < by1 ? y1 : by1;
            if (s[0] || s[1]) begin
              fl_v <= 1'b1;
              fl_t <= t;
              st   <= C_FL;
            end else st <= C_ROW;
            zp <= 1'b0;
          end
        C_FL:
          if (fl_rdy) begin
            fl_v <= 1'b0;
            st   <= C_FLW;
          end
        C_FLW:
          if (fl_done) st <= C_ROW;
        C_ROW:
          // a pass: colour (wm != 0), then z (zw)
          if (y > iy1) st <= C_NXT;
          else if ((zp ? !zw : wm == 24'd0)) begin
            if (zp) begin
              zp <= 1'b0;
              y  <= y + 13'sd1;
            end else zp <= 1'b1;
          end else begin
            bl0 <= ix0[4:2];
            bl1 <= ix1[4:2];
            b   <= ix0[4:2];
            if (rdr) begin
              rq_v <= 1'b1;
              rq_a <= {zp, t, y[4:0], ix0[4:2], 4'd0};
              rq_n <= 6'(ix1[4:2] - ix0[4:2]) + 6'd1;
              st   <= C_RD;
            end else st <= C_BW;
          end
        C_RD:
          if (rq_ack) begin
            rq_v <= 1'b0;
            st   <= C_BW;
          end
        C_BW: st <= C_BEAT;
        C_BEAT:
          // a beat w/ covered pixels goes out as 4 words and 4 fillers
          if (!rdr || fq_v) begin
            for (int k = 0; k < 4; k++) bw[k] <= rdr ? fq_d[32 * k +: 24] : 24'd0;
            if (cov_r != 4'd0) begin
              st  <= C_GRP;
              q   <= '0;
              qq  <= '0;
              be4 <= '0;
            end else if (b == bl1) begin
              st <= C_ROW;
              if (zp || !zw) begin
                zp <= 1'b0;
                y  <= y + 13'sd1;
              end else zp <= 1'b1;
            end else begin
              b  <= b + 3'd1;
              st <= C_BW;
            end
          end
        C_GRP:
          if (!g_v || g_rdy) begin
            g_v    <= 1'b1;
            g_d    <= qq[2] ? 32'd0 : {8'd0, nw};
            g_last <= qq == 4'd7;
            g_a    <= ba;
            g_be   <= {{4{be4[3]}}, {4{be4[2]}}, {4{be4[1]}}, {4{be4[0]}}};
            if (!qq[2]) be4[q] <= wok;
            qq <= qq + 4'd1;
            if (!qq[2]) q <= q + 2'd1;
            if (qq == 4'd7) begin
              if (b == bl1) begin
                st <= C_ROW;
                if (zp || !zw) begin
                  zp <= 1'b0;
                  y  <= y + 13'sd1;
                end else zp <= 1'b1;
              end else begin
                b  <= b + 3'd1;
                st <= C_BW;
              end
            end
          end
        C_NXT:
          if (!g_v) begin
            if (tx != tx1) begin
              tx <= tx + 5'd1;
              st <= C_TILE;
            end else if (ty != ty1) begin
              tx <= tx0;
              ty <= ty + 5'd1;
              st <= C_TILE;
            end else begin
              st   <= C_IDLE;
              done <= 1'b1;
            end
          end
        default: st <= C_IDLE;
      endcase
    end
  end

`ifndef SYNTHESIS
  // the shapes as copy_clear has them
  logic signed [12:0] c_h, c_lt, c_n, c_k, c_f2, c_yb, c_yf, c_y0, c_y1;
  logic               c_par;
  always_comb begin
    c_h   = 13'(hsz) + 13'sd1;
    c_lt  = (c_h - 13'sd1) & ~13'sd15;
    c_n   = (c_h - c_lt + 13'sd1) >>> 1;
    c_k   = cb ? 13'sd2 : 13'sd1;
    c_f2  = 13'(sy) + c_h - ((c_h <= 13'sd16 && cb) ? 13'sd3 : 13'sd1);
    c_yb  = 13'(sy);
    c_yf  = 13'(sy) + c_h;
    c_y0  = 13'(sy);
    c_y1  = 13'(sy) + c_h - 13'sd1;
    c_par = 1'b0;
    if (c_h[0]) begin
      c_y1  = c_y1 + 13'sd1;
      c_yf  = 13'(sy) + c_lt + ((c_n > c_k ? c_n - c_k : 13'sd0) <<< 1);
      c_par = 1'((c_n + c_k - 13'sd1) & 13'sd1);
    end else if (sy[0]) begin
      c_yb  = 13'(sy) + 13'sd1;
      c_yf  = c_f2;
      c_y1  = c_h > 13'sd16 ? c_f2 - 13'sd1 : c_f2 + 13'sd1;
      c_y0  = c_f2 < c_yb ? c_f2 : c_yb;
      c_par = 1'(((c_h >>> 1) + 13'(cb)) & 13'sd1);
    end
    c_y1 = c_y1 < 0 ? 13'sd0 : c_y1 > 13'sd527 ? 13'sd527 : c_y1;
  end
  always_ff @(posedge clk)
    if (!rst && st == C_SET && {y0, y1, yb, yf, par} != {c_y0, c_y1, c_yb, c_yf, c_par})
      $error("crl_copy_clr: rows %0d %0d whole %0d %0d par %0d", y0, y1, yb, yf, par);
`endif
endmodule
