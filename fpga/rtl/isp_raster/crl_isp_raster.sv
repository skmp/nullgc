// crl_isp_raster: the isp's walker (docs/fpga/RTL.md 6.1). For prim p in tile T, the coverage and z of every 4x2 block
// of bbox(p) x T, a block a clock: the bits of mdl_walk_start / mdl_walk_row / mdl_walk_next (fpga/model/mdl_pl.cpp)
// with the bbox cut of mdl_isp_prim (mdl_isp.cpp).
// after polly2-rtl polly2-core/rtl/isp/isp_primitive_iterator_pf.sv (the record reader runs ahead of the walker
// through a ring of records) and polly2-core/rtl/isp/isp_raster_line.sv (lanes of edge tests)
//
//   fetch  a prim ref takes 6 clocks of the setup store port (words 0-21; quads in the order 0 2 1 3 4 5, so that the
//          products' operands come first); prim refs every 6 clocks. An eot ref takes no fetch.
//   start  per prim and tile, on a fixed schedule from the fetch (a token a clock down tv / te): the bbox cut, 9
//          divides by 12 (2 lanes of crl_isp_raster_div), the edge and z start products (crl_isp_raster_mul, the
//          dsp blocks), the z steps and pixel offsets. Results go into a ring of NE records in small rams (mlab),
//          field by field; a record is complete PR_LAT + 10 clocks after its fetch began.
//   walk   a record at a time, in order: blocks left to right inside the cut bbox, quad rows top to bottom.
//          S0 accumulators (edges at the block's pixel 0, z at its first quad; an adder each for the load, the
//          next block and the next quad row) -> S1 edge bases of both rows, z of both quads -> S2 the block word
//          (8 edge sign sets from 21 bit sums, 8 z adders and gx_z_clamp). Blocks with m 0 are
//          dropped, except the prim's last, which carries `last`; a prim with no pixel in the tile gives one
//          word, m 0, first and last. A stall (rb_rdy low with a word out) holds S0-S2; the start runs on.
//
// Exact for every record word that setup makes: p->dx[k] / 12 and p->dy[k] / 12 fit 18 bits signed (setup gives 16,
// COMMANDS.md 6.8; the start products' port width and S2's 21 bit edge sums), and the edges close (the sums of the
// three dx / 12 and of the three dy / 12 are 0: the third edge's start product is minus the other two's), and
// x0 <= x1, y0 <= y1 (setup drops the others). The divides are exact for every e and bias (the model's floor is
// 64 bits).
// Latency: the first block PR_LAT + 14 clocks after a ref when nothing is in flight (16 at PR_LAT 2, the plan's 12
// counts from the ref too: 4 over); a block a clock; a prim whose record is complete starts the clock after the
// previous prim's last block (no idle clock). PR_LAT >= 1 (a registered ram port).
// A flush ref (pf_flush, the cp freeing a state slot: mdl_isp_flush) takes no fetch and leaves as a word of its own
// in ref order: rb_flush, m 0, no first / last / eot, for isp_hsr to close its open batch.
//
// z plane, 2^-15 units: the model's pixel is gx_z_clamp(sx46((v << 3 | lo) + o)) and o's low 14 bits are 0, so only
// v[42:11] + o[45:14] is added (32 bits; lo and the low v bits only carry inside the accumulators). Of the 4
// offsets, o0 = -o3 and o2 = -o1 before the cut of the low 14 bits: ~o3 + (o3[13:0] == 0) and the same for o1.
module crl_isp_raster #(
  parameter  int PR_LAT = 2,
  parameter  int TYW    = 5,  // tile y bits (RTL.md 4.3: ty 0 .. 16 , 528 efb lines)
  parameter int TW     = 5 + TYW
) (
  input  logic          clk,
  input  logic          rst,
  // prim refs
  input  logic          pf_v,
  output logic          pf_rdy,
  input  logic [5:0]    pf_prim,
  input  logic [1:0]    pf_slot,
  input  logic [TW-1:0] pf_tile,  // tx bits 0-4 , ty above
  input  logic          pf_eot,
  input  logic          pf_flush,  // not w/ pf_eot
  // setup store read port (RTL.md 4.1): pr_d[32 i +: 32] is word 4 pr_q + i , PR_LAT clocks after pr_re
  output logic          pr_re,
  output logic [5:0]    pr_slot,
  output logic [5:0]    pr_q,
  input  logic [127:0]  pr_d,
  // block stream (RTL.md 4.3): pixel i at x = 4 bx + (i & 3) , y = 2 r + (i >> 2) ; z of pixel i at rb_z[24 i +: 24]
  output logic          rb_v,
  input  logic          rb_rdy,
  output logic [5:0]    rb_prim,
  output logic [1:0]    rb_slot,
  output logic [TW-1:0] rb_tile,
  output logic [3:0]    rb_r,
  output logic [2:0]    rb_bx,
  output logic [7:0]    rb_m,
  output logic [191:0]  rb_z,
  output logic          rb_first,
  output logic          rb_last,
  output logic          rb_eot,
  output logic          rb_flush,
  // RTL.md 4.16: no ref in the record ring , no block in S1 or the output
  output logic          idle
);
  localparam int NE = 4;              // records in the ring
  localparam int A  = PR_LAT;         // token of the first quad's data
  localparam int NJ = PR_LAT + 10;    // tokens
  generate
  if (PR_LAT < 1) begin : g_lat
    
`ifndef SYNTHESIS
    $error("crl_isp_raster: PR_LAT >= 1");
`endif

  end
  endgenerate

  // ============================================================================================ fetch , records
  logic [1:0] wp, rp;
  logic [2:0] used;
  logic [NE-1:0] done;
  logic       ib, fr;
  logic [2:0] ic;
  logic       acc, accp;
  assign acc  = pf_v && pf_rdy;
  assign accp = acc && !pf_eot && !pf_flush;

  // the quad issued k-th
  function automatic logic [5:0] ord(input logic [2:0] k);
    case (k)
      3'd1: ord = 6'd2;
      3'd2: ord = 6'd1;
      default: ord = {3'd0, k};
    endcase
  endfunction

  logic          ib_n;
  logic [2:0]    ic_n, used_n;
  always_comb begin
    ib_n = ib;
    ic_n = ic;
    if (accp) begin
      ib_n = 1'b1;
      ic_n = 3'd0;
    end else if (ib) begin
      if (ic == 3'd5) ib_n = 1'b0;
      else ic_n = ic + 3'd1;
    end
    used_n = used + 3'(acc) - 3'(fr);
  end
  always_ff @(posedge clk) begin
    ib <= ib_n;
    ic <= ic_n;
    pr_re <= ib_n;
    pr_q <= ord(ic_n);
    if (accp) pr_slot <= pf_prim;
    if (rst) begin
      ib     <= 1'b0;
      pr_re  <= 1'b0;
      wp     <= '0;
      used   <= '0;
      pf_rdy <= 1'b0;
    end else begin
      if (acc) wp <= wp + 2'd1;
      used <= used_n;
      // a free record and the port free next clock (the last quad of a fetch issues while the next ref is taken)
      pf_rdy <= used_n != 3'(NE) && (!ib_n || ic_n == 3'd5);
    end
  end

  // tokens: tv[j] , te[j] (record) , tt[j] (tile) during clock j of a fetch (j 0: quad 0 issued)
  logic          tv [NJ];
  logic [1:0]    te [NJ];
  logic [TW-1:0] tt [A+1];
  always_ff @(posedge clk) begin
    tv[0] <= accp;
    te[0] <= wp;
    tt[0] <= pf_tile;
    for (int j = 1; j < NJ; j++) begin
      tv[j] <= tv[j-1];
      te[j] <= te[j-1];
    end
    for (int j = 1; j <= A; j++) tt[j] <= tt[j-1];
    if (rst)
      for (int j = 0; j < NJ; j++) tv[j] <= 1'b0;
  end

  // ============================================================================================ record rams
  // start fields (read at ip , the record the walker loads next)
  logic [25:0] r_e0 [NE], r_e1 [NE], r_e2 [NE];
  logic [42:0] r_v [NE];
  logic [6:0]  r_s0 [NE];             // bx0 , r0
  logic        r_emp [NE], r_eot [NE], r_fl [NE];  // bbox x tile empty , an eot / flush ref (r_eot set for both)
  logic [TW+7:0] r_id [NE];           // tile , slot , prim
  // const fields: one word a record , written at A+7. kn: the record the walker loads next (read at kp's next value) ;
  // kc: the one being walked , from kn on a load. kn and kc are the ram's own two registers: the walk's adders start
  // from its output register
  typedef struct packed {
    logic [19:0] bb;                  // x0l , x1l , y0l , y1l
    logic [17:0] dx0, dx1, dx2, dy0, dy1, dy2;  // / 12 , 18 bits as the dsp's
    logic [42:0] zdx, zdy;
    logic [65:0] o;                   // o3 , o1 , c0 , c2
  } kst_t;
  kst_t r_k [NE];
  // x1l's block and y1l's quad row again , registers: the walk's last block / last row compares (kc's M10K to the
  // edges' adders through them was a critical path)
  logic [2:0]  r_x1 [NE];
  logic [3:0]  r_y1 [NE];
  // the walk's first block is the bbox's last / its first quad row the last one: compared as the record is written (the
  // record's pick , then the compare , was the load's critical path)
  logic [NE-1:0] r_re, r_rl;
  kst_t kw, kn, kc;

  // ============================================================================================ start
  logic [31:0] w0, w1, w2, w3;
  assign {w3, w2, w1, w0} = pr_d;

  // quad 0 (bbox): offsets from the tile origin , 13 bits signed (the origin's low 5 bits are 0)
  logic signed [12:0] d0, d1, f0, f1;
  logic [7:0]         tx, ty;
  assign tx = 8'(tt[A][4:0]);
  assign ty = 8'(tt[A][TW-1:5]);
  always_ff @(posedge clk) begin
    d0 <= {w0[12:5] - tx, w0[4:0]};
    f0 <= {w1[12:5] - ty, w1[4:0]};
    d1 <= {w2[12:5] - tx, w2[4:0]};
    f1 <= {w3[12:5] - ty, w3[4:0]};
  end
  // the cut: bbox x tile in tile pixels , the walk's first block (bx0 = x0l >> 2 , r0 = y0l >> 1) and its offsets from
  // the edges' reference pixel and the z plane's first quad (mdl_walk_start's ox , oy , i , j w/ X0 , y at the block) ,
  // negated: - ox = d0 < 0 ? d0 : d0 & 3 needs no adder
  logic [4:0]         x0l, x1l, y0l, y1l;
  logic               emp;
  logic signed [12:0] ox, oy, ci, cj, ci3, cj3;
  always_comb begin
    x0l = d0 < 0 ? 5'd0 : d0[4:0];
    x1l = d1 > 31 ? 5'd31 : d1[4:0];
    y0l = f0 < 0 ? 5'd0 : f0[4:0];
    y1l = f1 > 31 ? 5'd31 : f1[4:0];
    // outside the tile on a side (x0 <= x1 , y0 <= y1: the cut isn't empty when both ends are in or beyond it)
    emp = (!d0[12] && d0[11:5] != 0) || d1[12] || (!f0[12] && f0[11:5] != 0) || f1[12];
  end
  always_ff @(posedge clk) begin
    if (tv[A+1]) begin
      ox <= d0 < 0 ? d0 : $signed(13'(d0[1:0]));
      oy <= f0 < 0 ? f0 : $signed(13'(f0[0]));
      ci <= d0 < 0 ? d0 >>> 1 : $signed(13'(d0[1]));
      cj <= f0 < 0 ? f0 >>> 1 : 13'sd0;
      kw.bb <= {x0l, x1l, y0l, y1l};
      r_s0[te[A+1]] <= {x0l[4:2], y0l[4:1]};
      r_emp[te[A+1]] <= emp;
    end
    if (tv[A+2]) begin
      ci3 <= ci + (ci <<< 1);
      cj3 <= cj + (cj <<< 1);
    end
  end

  // the divides: lane 0 dy0 dy1 dx2 e0 e2 , lane 1 dx1 dx0 dy2 e1 (clocks A+1 .. A+5) , out 4 clocks later ;
  // the edges w/ the bias bit
  logic [31:0] h0, h1, h2, h3, h4, n0, n1;
  logic [2:0]  bias;
  logic        tr0, tr1, bi0, bi1;
  logic [25:0] l0, l1;
  always_comb begin
    n0  = h4;
    n1  = h3;
    tr0 = 1'b0;
    tr1 = 1'b0;
    bi0 = bias[2];
    bi1 = bias[1];
    if (tv[A+1] || tv[A+2] || tv[A+3]) begin
      tr0 = 1'b1;
      tr1 = 1'b1;
      bi0 = 1'b0;
      bi1 = 1'b0;
    end
    if (tv[A+1]) begin
      n0 = w2;
      n1 = w0;
    end else if (tv[A+2]) begin
      n0 = h0;
      n1 = w3;
    end else if (tv[A+3]) begin
      n0 = h1;
      n1 = w0;
    end else if (tv[A+4]) begin
      n0  = h2;
      bi0 = bias[0];
    end
  end
  crl_isp_raster_div u_d0 (.clk(clk), .n(n0), .tr(tr0), .b(bi0), .q(l0));
  crl_isp_raster_div u_d1 (.clk(clk), .n(n1), .tr(tr1), .b(bi1), .q(l1));
  always_ff @(posedge clk) begin
    if (tv[A+1]) begin
      h0 <= w3;
      h1 <= w1;
    end
    if (tv[A+2]) begin
      h2 <= w0;
      h3 <= w1;
      h4 <= w2;
    end
    if (tv[A+3]) bias <= w1[2:0];
  end

  // z words (quads 4 , 5) and the products ; every sum of two
  logic [42:0] kz, zdx, zdy, pxy;
  logic [45:0] sx, sy;
  logic [35:0] x3, y3;                // 3 (s & ~3FF) >> 10
  logic [34:0] os, od;                // 6 (sx & ~3FF) +- 6 (sy & ~3FF) >> 11
  logic [25:0] p0, p1, p01;
  logic [42:0] zxl, zyl, px, py;
  logic [15:0] zxh, zyh;
  assign zdx = sx[42:0] + {sx[41:0], 1'b0};
  assign zdy = sy[42:0] + {sy[41:0], 1'b0};
  assign os  = x3[34:0] + y3[34:0];
  assign od  = x3[34:0] - y3[34:0];
  crl_isp_raster_mul u_mul (
    .clk(clk), .ld0(tv[A+5]), .ld1(tv[A+6]), .ldz(tv[A+5]),
    .ia0(l1[17:0]), .ia1(l1[17:0]), .ib0(l0[17:0]), .ib1(l0[17:0]), .iox(ox), .ioy(oy),
    .isx(sx[42:0]), .isy({w1[10:0], w0}), .ibi(ci3), .ibj(cj3),
    .e0(p0), .e1(p1), .zxl(zxl), .zyl(zyl), .zxh(zxh), .zyh(zyh)
  );
  always_ff @(posedge clk) begin
    if (tv[A+4]) begin
      kz <= {w1[13:0], w0[31:3]};
      sx <= {w3[13:0], w2};
    end
    if (tv[A+5]) sy <= {w1[13:0], w0};
    // pixel offsets (pl_ofs , GX_PL_Z): x = 6 (sx & ~3FF) , o3 = x + y , o1 = x - y , the low 14 bits cut
    if (tv[A+6]) begin
      x3 <= {sx[45:11] + sx[44:10], sx[10]};
      y3 <= {sy[45:11] + sy[44:10], sy[10]};
    end
    if (tv[A+7]) begin
      px <= {zxl[42:27] + zxh, zxl[26:0]};
      py <= {zyl[42:27] + zyh, zyl[26:0]};
      r_x1[te[A+7]] <= kw.bb[14:12];
      r_y1[te[A+7]] <= kw.bb[4:1];
      r_re[te[A+7]] <= kw.bb[19:17] == kw.bb[14:12];
      r_rl[te[A+7]] <= kw.bb[9:6] == kw.bb[4:1];
      r_k[te[A+7]] <= '{kw.bb, kw.dx0, kw.dx1, l0[17:0], kw.dy0, kw.dy1,
                                     l1[17:0], zdx, zdy, {os[34:3], od[34:3], os[2:0] == 3'd0,
                                     od[2:0] == 3'd0}};
    end
    if (tv[A+8]) begin
      pxy <= px + py;
      p01 <= p0 + p1;
    end
    if (tv[A+9]) r_v[te[A+9]] <= kz - pxy;
    // the divides' results
    if (tv[A+5]) begin
      kw.dy0 <= l0[17:0];
      kw.dx1 <= l1[17:0];
    end
    if (tv[A+6]) begin
      kw.dy1 <= l0[17:0];
      kw.dx0 <= l1[17:0];
    end
    // edges at the first block: floor((e - bias) / 12) + the products , the third edge less the other two's
    if (tv[A+8]) begin
      r_e0[te[A+8]] <= l0 - p0;
      r_e1[te[A+8]] <= l1 - p1;
    end
    if (tv[A+9]) r_e2[te[A+9]] <= l0 + p01;
    if (acc) begin
      r_id[wp]  <= {pf_tile, pf_slot, pf_prim};
      r_eot[wp] <= pf_eot || pf_flush;
      r_fl[wp]  <= pf_flush;
    end
  end

  // ============================================================================================ walk
  logic          adv, wk, ld, lastp, ceot, cfl, cemp, sent;
  logic [1:0]    ip;                 // the next record to load: the one after rp's in a walk , else rp's
  logic [1:0]    kp;                 // ip as a flop , for kn only: read by it , Quartus makes M10Ks of the start fields too ,
                                     // their bare output in front of the edges' adders
  logic [2:0]    bx;
  logic [3:0]    r;
  logic [25:0]   ec [3], er [3], kdx [3], kdy [3];
  logic [42:0]   vc, vr;

  logic [6:0]    s0;
  logic [1:0]    fl;
  logic          stp;
  logic          re, rl;             // bx , r at the bbox's last block / quad row
  logic [25:0]   ea [3], eb [3], es [3];
  logic [42:0]   va0, vb0, vs;
  assign adv = !rb_v || rb_rdy;
  assign ip  = wk ? rp + 2'd1 : rp;
  assign kdx = '{26'(signed'(kc.dx0)), 26'(signed'(kc.dx1)), 26'(signed'(kc.dx2))};
  assign kdy = '{26'(signed'(kc.dy0)), 26'(signed'(kc.dy1)), 26'(signed'(kc.dy2))};
  always_ff @(posedge clk) begin
    kn <= r_k[kp + 2'(ld)];
    if (ld) kc <= kn;
  end
  assign s0  = r_s0[ip];
  assign fl  = {r_emp[ip], r_eot[ip]};
  assign lastp = ceot || cemp || (re && rl);
  assign ld    = wk ? adv && lastp && done[ip] : done[ip];
  assign fr    = wk && adv && lastp;

  // one adder an edge (and z) for the three moves: load (the record's + 0) , next quad row (the row start's + 2 dy) ,
  // next block (+ 4 dx) ; the row start takes the sum on a load or a new row
  assign stp = wk && adv && !lastp;
  always_comb begin
    for (int k = 0; k < 3; k++) begin
      ea[k] = ld ? (k == 0 ? r_e0[ip] : k == 1 ? r_e1[ip] : r_e2[ip]) : re ? er[k] : ec[k];
      eb[k] = ld ? 26'd0 : re ? {kdy[k][24:0], 1'b0} : {kdx[k][23:0], 2'b0};
      es[k] = ea[k] + eb[k];
    end
    va0 = ld ? r_v[ip] : re ? vr : vc;
    vb0 = ld ? 43'd0 : re ? kc.zdy : {kc.zdx[41:0], 1'b0};
    vs  = va0 + vb0;
  end
  always_ff @(posedge clk) begin
    if (ld || stp) begin
      ec <= es;
      vc <= vs;
    end
    if (ld || (stp && re)) begin
      er <= es;
      vr <= vs;
    end
    if (ld) begin
      re <= r_re[ip];  // an empty prim's and an eot's: not looked at (lastp)
      rl <= r_rl[ip];
    end else if (stp) begin
      re <= (re ? kc.bb[19:17] : bx + 3'd1) == r_x1[rp];
      if (re) rl <= r + 4'd1 == r_y1[rp];
    end
    if (stp) begin
      if (re) begin
        bx <= kc.bb[19:17];
        r  <= r + 4'd1;
      end else
        bx <= bx + 3'd1;
    end
    if (ld) begin
      bx   <= fl != 2'd0 ? 3'd0 : s0[6:4];
      r    <= fl != 2'd0 ? 4'd0 : s0[3:0];
      cemp <= fl[1];
      ceot <= fl[0];
      cfl  <= r_fl[ip];
    end
    if (rst) begin
      wk   <= 1'b0;
      rp   <= '0;
      kp   <= '0;
      done <= '0;
    end else begin
      if (fr) rp <= rp + 2'd1;
      kp <= kp + 2'(ld);
      if (ld) wk <= 1'b1;
      else if (fr) wk <= 1'b0;
      for (int e = 0; e < NE; e++) begin
        if (fr && rp == 2'(e)) done[e] <= 1'b0;
        if ((tv[A+9] && te[A+9] == 2'(e)) || (acc && !accp && wp == 2'(e))) done[e] <= 1'b1;
      end
    end
  end

  // S1: the edges at pixel 0 of both rows , z of both quads , the bbox mask
  logic [3:0] cm;
  logic [1:0] rm;
  assign cm = (bx == kc.bb[19:17] ? 4'hF << kc.bb[16:15] : 4'hF) & (bx == kc.bb[14:12] ? 4'hF >> ~kc.bb[11:10] : 4'hF);
  assign rm = {!(r == kc.bb[4:1] && !kc.bb[0]), !(r == kc.bb[9:6] && kc.bb[5])};
  logic          s1v, s1l, s1e, s1f;
  logic [25:0]   b0 [3], s1dx [3];
  logic [20:0]   s1d3 [3];  // 3 dx , made here: 2 dx + dx in S2 was a second adder in front of the word's valid
  logic [20:0]   b1 [3];  // the low 19 bits of b0 + dy , signed
  logic [42:0]   va, vb;
  logic [65:0]   s1o;
  logic [7:0]    bm;
  logic [TW+7:0] s1id;
  logic [3:0]    s1r;
  logic [2:0]    s1bx;
  always_ff @(posedge clk) begin
    if (adv) begin
      s1v <= wk;
      s1l <= lastp && !ceot;
      s1e <= ceot;
      s1f <= cfl;
      for (int k = 0; k < 3; k++) begin
        b0[k]   <= ec[k];
        b1[k]   <= {2'd0, ec[k][18:0]} + kdy[k][20:0];
        s1dx[k] <= kdx[k];
        s1d3[k] <= {kdx[k][19:0], 1'b0} + kdx[k][20:0];
      end
      va   <= vc;
      vb   <= vc + kc.zdx;
      s1o  <= kc.o;
      s1id <= r_id[rp];
      s1r  <= r;
      s1bx <= bx;
      // the walk stays in the cut's blocks: only its first / last column and row are partial
      bm <= ceot || cemp ? 8'd0 : {rm[1] ? cm : 4'd0, rm[0] ? cm : 4'd0};
    end
    if (rst) s1v <= 1'b0;
  end

  // S2: the 8 pixels' edge signs and z (v + o , the negated offsets as ~o w/ a carry in: {v , 1} + {~o , c}). an
  // edge's sign at b + r dy + c dx (r = 0 , 1 , c = 0 .. 3 , |r dy + c dx| < 2^19 as dx , dy fit 18 bits): the low 19
  // bits of b plus r dy + c dx in 21 bits (3 dx from S1) carry -1 , 0 or 1 into b's top 7 , whose sign flips
  // only at x3F + 1 and x00 - 1
  logic [7:0]   m;
  logic [191:0] z;
  logic [20:0]  q1 [2][3], q2 [2][3], q3 [2][3];
  always_comb
    for (int rr = 0; rr < 2; rr++)
      for (int k = 0; k < 3; k++) begin
        q1[rr][k] = (rr == 1 ? b1[k] : {2'd0, b0[k][18:0]}) + s1dx[k][20:0];
        q2[rr][k] = {(rr == 1 ? b1[k][20:1] : {2'd0, b0[k][18:1]}) + s1dx[k][19:0], rr == 1 ? b1[k][0] : b0[k][0]};
        q3[rr][k] = (rr == 1 ? b1[k] : {2'd0, b0[k][18:0]}) + s1d3[k];
      end
  function automatic logic sgn(input logic [6:0] h, input logic [1:0] c);
    sgn = h[6] ^ (c == 2'b01 && h[5:0] == 6'h3F) ^ (c == 2'b11 && h[5:0] == 6'h00);
  endfunction
  always_comb begin
    logic [6:0]  hb;
    logic [1:0]  cb;
    logic [32:0] o, t;
    for (int i = 0; i < 8; i++) begin
      m[i] = bm[i];
      for (int k = 0; k < 3; k++) begin
        hb = b0[k][25:19];
        case (i[1:0])
          2'd0: cb = i[2] ? b1[k][20:19] : 2'd0;
          2'd1: cb = q1[i>>2][k][20:19];
          2'd2: cb = q2[i>>2][k][20:19];
          default: cb = q3[i>>2][k][20:19];
        endcase
        m[i] = m[i] && !sgn(hb, cb);
      end
      case ({i[2], i[0]})
        2'd0: o = {~s1o[65:34], s1o[1]};
        2'd1: o = {s1o[33:2], 1'b0};
        2'd2: o = {~s1o[33:2], s1o[0]};
        default: o = {s1o[65:34], 1'b0};
      endcase
      t = {i[1] ? vb[42:11] : va[42:11], 1'b1} + o;
      z[24*i+:24] = t[32] ? 24'd0 : t[31:26] != 6'd0 ? 24'hFFFFFF : t[25:2];
    end
  end
  logic emit;
  assign idle = used == 3'd0 && !s1v && !rb_v;
  assign emit = s1v && (m != 8'd0 || s1l || s1e);
  always_ff @(posedge clk) begin
    if (adv) begin
      rb_v <= emit;
      {rb_tile, rb_slot, rb_prim} <= s1id;
      rb_r     <= s1r;
      rb_bx    <= s1bx;
      rb_m     <= m;
      rb_z     <= z;
      rb_first <= !sent && !s1e;
      rb_last  <= s1l;
      rb_eot   <= s1e && !s1f;
      rb_flush <= s1f;
      if (emit && !s1e) sent <= !s1l;
    end
    if (rst) begin
      rb_v <= 1'b0;
      sent <= 1'b0;
    end
  end

`ifndef SYNTHESIS
  // kp against ip , kc against the record's word read at rp's next value
  kst_t kr;
  always_ff @(posedge clk) begin
    kr <= r_k[fr ? rp + 2'd1 : rp];
    if (!rst && kp != ip) $error("crl_isp_raster: the next record");
    if (!rst && wk && !ceot && kc != kr) $error("crl_isp_raster: the record's const word");
  end
  always_ff @(posedge clk)
    if (!rst && wk && !cemp && !ceot && (re != (bx == kc.bb[14:12]) || rl != (r == kc.bb[4:1])))
      $error("crl_isp_raster: the last block / row registers");
  always_ff @(posedge clk)
    for (int k = 0; k < 3; k++)
      if (!rst && s1v && s1d3[k] != {s1dx[k][19:0], 1'b0} + s1dx[k][20:0]) $error("crl_isp_raster: 3 dx");
`endif
endmodule
