// crl_isp_hsr: hidden surface removal of the ISP (docs/fpga/RTL.md 6.2, COMMANDS.md 6.2 - 6.5): the depth test and
// update of 8 lanes (a 4x2 block a clock) against the z port of the tile buffer, the field mask, the fog coverage,
// the batch tag buffer, the batch rules, the cutter and the span queue. Bit exact with mdl_isp_tile_begin /
// mdl_isp_prim / mdl_isp_tile_end (fpga/model/mdl_isp.cpp) for the spans' prim, row, mask, flags and order and the
// z plane; the fog bits of quads w/o a mask bit are 0 (the model's ordered spans have them; nothing reads them).
//
//   s0  the input skid's head (crl_skid: blk_rdy is a flop). A prim's first block chooses its tag buffer place
//       (join the open batch: same key {FMT, WMASK}, under BATCH_MAX; else fresh: the next buffer, once the cutter
//       is done with it) and waits for the late-z drain (an ISPZ prim: no ordered PEZ prim's span left in the
//       queue, pez_busy low); it waits until the blocks ahead are no tag prim's (a prim's npx is known when its
//       last block is in sW), and moves a clock after. An eot waits for the pipe to empty, closes
//       the open batch (eot on its last span) or queues an eot marker, and toggles zb.
//   s1  z read (zr_re / zr_a from flops)          .. s(ZR_LAT) the tag buffer read (y copy) for the merge
//   sZ  z data (ZR_LAT after s1), forwarded from the ZR_LAT writes before sW's; 8 lanes of mdl_ztest; rows
//       (covered, field, pass), fog bits, z write mask; the tag merge base (untouched blocks read as 0)
//   sW  z write (zw_* from flops); the tag write (winners' {fog bits, index, valid}, read-modify-write); at a prim's
//       last block with pixels: its rm table word, and the batch rules (open, join, close)
// A block a clock in, a span a clock out; 1 bubble at a prim's first block, 4 behind a tag prim (ZR_LAT 1).
module crl_isp_hsr
  import crl_isp_hsr_pkg::*;
#(
  parameter int BATCH_MAX = 32,
  parameter int SPANQ_PX  = 512,
  parameter int SPANQ_LG  = 8,
  parameter int ZR_LAT    = 1
) (
  input  logic         clk,
  input  logic         rst,
  // block stream (RTL.md 4.3)
  input  logic         blk_v,
  output logic         blk_rdy,
  input  logic [5:0]   blk_prim,
  input  logic [1:0]   blk_slot,
  input  logic [8:0]   blk_tile,
  input  logic [3:0]   blk_r,
  input  logic [2:0]   blk_bx,
  input  logic [7:0]   blk_m,
  input  logic [191:0] blk_z,
  input  logic         blk_first,
  input  logic         blk_last,
  input  logic         blk_eot,
  // state port (RTL.md 4.2): the header's ISP word and WMASK
  input  logic         bp_v,
  input  logic         bp_h,
  input  logic [1:0]   bp_slot,
  input  logic [31:0]  bp_d,
  input  logic [31:0]  st_isp,
  input  logic [23:0]  st_wmask,
  input  logic         pez_busy,
  // span stream (RTL.md 4.4)
  output logic         sp_v,
  input  logic         sp_rdy,
  output logic [5:0]   sp_prim,
  output logic [1:0]   sp_slot,
  output logic [8:0]   sp_tile,
  output logic [3:0]   sp_row,
  output logic [63:0]  sp_mask,
  output logic         sp_pez,
  output logic         sp_last_batch,
  output logic         sp_eot,
  output logic         sp_last_prim,
  output logic [63:0]  sp_fm,
  // z port (RTL.md 4.5), lane i = (x & 3, y & 1) of the block
  output logic         zb,
  output logic         zr_re,
  output logic [6:0]   zr_a,
  input  logic [191:0] zr_d,
  output logic [7:0]   zw_m,
  output logic [6:0]   zw_a,
  output logic [191:0] zw_d
);
  localparam int L = ZR_LAT, NS = 1 + ZR_LAT;  // stages 1 .. NS (NS: sZ), then sW

  // ------------------------------------------------------------------------------------------------ state slots
  logic [17:0] isp_q [4];
  logic [23:0] wm_q [4];

  always_ff @(posedge clk)
    if (bp_v && bp_h) begin
      isp_q[bp_slot] <= st_isp[17:0];
      wm_q[bp_slot]  <= st_wmask;
    end

  // ------------------------------------------------------------------------------------------------ s0
  logic         s0_v /* verilator public_flat_rd */;  // the bench reloads a state slot once s0 is empty
  logic         s0_adv, s0_first, s0_last, s0_eot;
  logic [226:0] s0_d;
  logic [5:0]   s0_prim;
  logic [1:0]   s0_slot;
  logic [8:0]   s0_tile;
  logic [3:0]   s0_r;
  logic [2:0]   s0_bx;
  logic [7:0]   s0_m;
  logic [191:0] s0_z, s0_zz;
  logic [17:0]  ii;
  logic [26:0]  s0_key;
  logic         s0_ispz, s0_tc, s0_ord;

  crl_skid #(.W(227)) u_in (
    .clk(clk), .rst(rst), .i_v(blk_v), .i_rdy(blk_rdy),
    .i_d({blk_prim, blk_slot, blk_tile, blk_r, blk_bx, blk_m, blk_z, blk_first, blk_last, blk_eot}),
    .o_v(s0_v), .o_rdy(s0_adv), .o_d(s0_d));
  assign {s0_prim, s0_slot, s0_tile, s0_r, s0_bx, s0_m, s0_z, s0_first, s0_last, s0_eot} = s0_d;

  assign ii      = isp_q[s0_slot];
  assign s0_ispz = ii[I_ISPZ];
  assign s0_tc   = !ii[I_NOSHADE];
  assign s0_ord  = !ii[I_NOSHADE] && !ii[I_BATCH];
  assign s0_key  = {ii[I_FMT +: 3], wm_q[s0_slot]};
  for (genvar l = 0; l < 8; l++) begin : g_zz
    assign s0_zz[24 * l +: 24] = ii[I_Z16] ? {s0_z[24 * l + 8 +: 16], 8'd0} : s0_z[24 * l +: 24];
  end

  // ------------------------------------------------------------------------------------------------ fill state
  logic            ob_v, ob, fp, ep, c_fr, c_tgt;
  logic [5:0]      cnt;
  logic [26:0]     key_q;
  logic [1:0]      cl, d_ord, d_pez, d_eot;
  logic [1:0][4:0] d_n;
  logic [1:0][8:0] d_tile;
  logic [8:0]      ep_tile;
  logic [7:0]      pez_n;
  logic [15:0]     rm_acc, rm_cur;
  logic [4:0]      cr_b;

  // pipe
  logic             p_v [1:NS];
  blk_t             p [1:NS];
  logic [191:0]     p_zz [1:NS];
  logic [L:1]       mz;
  logic             w_v, w_te, ne_run, ne;
  blk_t             w;
  logic [191:0]     w_zz;
  logic [7:0]       w_wm, w_rows, w_f;
  logic [79:0]      w_tb, w_td;
  logic             h_v [1:L];
  logic [7:0]       h_wm [1:L];
  logic [191:0]     h_zz [1:L];
  logic [6:0]       h_a [1:L];

  logic       dq_go, dq_fr, dq_tgt;
  logic [4:0] dq_b;
  logic       ev, pez_inc, key_eq, join_, fresh, free, busy_tc, busy_any, hold, cut_act;
  logic       done_v, done_b, ep_take, sp_pop;

  assign rm_cur  = (w.first ? 16'd0 : rm_acc) | (w_rows != '0 ? 16'd1 << w.r : 16'd0);
  // the prim has pixels through the block in sW
  assign ne      = (!w.first && ne_run) || w_rows != '0;
  assign ev      = w_v && w.last && w.tc && ne;
  assign pez_inc = ev && w.ord && w.pez;
  // a first block decides once no tag prim's block is ahead (s1 .. sW): the state is final
  assign key_eq  = s0_key == key_q;
  assign join_   = s0_tc && !s0_ord && ob_v && key_eq && cnt < 6'(BATCH_MAX);
  assign fresh   = s0_tc && !join_;
  assign free    = !cl[fp];

  always_comb begin
    busy_tc  = w_v && w.tc;
    busy_any = w_v;
    for (int k = 1; k <= NS; k++) begin
      busy_tc  = busy_tc || (p_v[k] && p[k].tc);
      busy_any = busy_any || p_v[k];
    end
  end
  // a first block's place is chosen a clock before it moves (dq_*): nothing ahead of it can change the state in
  // between (no tag prim's block is in s1 .. sW)
  assign hold   = busy_tc || (s0_ispz && (pez_n != '0 || pez_busy)) || (fresh && !free);
  assign s0_adv = s0_v && (s0_eot ? !busy_any && (ob_v || !(cut_act || cl != '0 || ep)) : !s0_first || dq_go);

  always_ff @(posedge clk) begin
    if (rst) dq_go <= 1'b0;
    else dq_go <= s0_v && s0_first && !s0_eot && !hold && !dq_go;
    dq_fr  <= fresh;
    dq_tgt <= join_ ? ob : fp;
    dq_b   <= join_ ? cnt[4:0] : 5'd0;
  end

  always_ff @(posedge clk) begin
    if (rst) begin
      ob_v  <= 1'b0;
      ob    <= 1'b0;
      fp    <= 1'b0;
      cnt   <= '0;
      cl    <= '0;
      ep    <= 1'b0;
      zb    <= 1'b0;
      pez_n <= '0;
    end else begin
      if (done_v) cl[done_b] <= 1'b0;
      if (ep_take) ep <= 1'b0;
      pez_n <= pez_n + (pez_inc ? 8'd1 : 8'd0) - (sp_pop && sp_pez && sp_last_prim ? 8'd1 : 8'd0);
      if (ev) begin
        if (!w.fr) cnt <= cnt + 6'd1;
        else begin
          if (ob_v) begin
            cl[ob]    <= 1'b1;
            d_n[ob]   <= 5'(cnt - 6'd1);
            d_eot[ob] <= 1'b0;
          end
          fp            <= !fp;
          d_tile[w.tgt] <= w.tile;
          d_ord[w.tgt]  <= w.ord;
          d_pez[w.tgt]  <= w.ord && w.pez;
          if (w.ord) begin
            ob_v         <= 1'b0;
            cl[w.tgt]    <= 1'b1;
            d_n[w.tgt]   <= '0;
            d_eot[w.tgt] <= 1'b0;
          end else begin
            ob_v  <= 1'b1;
            ob    <= w.tgt;
            cnt   <= 6'd1;
            key_q <= w.key;
          end
        end
      end
      if (s0_adv && s0_eot) begin
        zb <= !zb;
        if (ob_v) begin
          ob_v      <= 1'b0;
          cl[ob]    <= 1'b1;
          d_n[ob]   <= 5'(cnt - 6'd1);
          d_eot[ob] <= 1'b1;
        end else begin
          ep      <= 1'b1;
          ep_tile <= s0_tile;
        end
      end
    end
    if (s0_adv && s0_first) begin
      c_fr  <= dq_fr;
      c_tgt <= dq_tgt;
      cr_b  <= dq_b;
    end
    if (w_v) begin
      rm_acc <= rm_cur;
      ne_run <= ne;
    end
  end

  // ------------------------------------------------------------------------------------------------ s1 .. sZ
  blk_t nb;
  always_comb begin
    nb.prim  = s0_prim;
    nb.slot  = s0_slot;
    nb.tile  = s0_tile;
    nb.r     = s0_r;
    nb.bx    = s0_bx;
    nb.m     = s0_m;
    nb.first = s0_first;
    nb.last  = s0_last;
    nb.ispz  = s0_ispz;
    nb.zupd  = ii[I_ZUPD];
    nb.early = ii[I_EARLY];
    nb.zf    = ii[I_ZFUNC +: 3];
    nb.on    = ii[I_LINES +: 2];
    nb.tc    = s0_tc;
    nb.ord   = s0_ord;
    nb.pez   = ii[I_PEZ];
    nb.fr    = s0_first ? dq_fr : c_fr;
    nb.tgt   = s0_first ? dq_tgt : c_tgt;
    nb.b     = s0_first ? dq_b : cr_b;
    nb.key   = s0_key;
  end

  always_ff @(posedge clk) begin
    if (rst)
      for (int k = 1; k <= NS; k++) p_v[k] <= 1'b0;
    else begin
      p_v[1] <= s0_adv && !s0_eot;
      for (int k = 2; k <= NS; k++) p_v[k] <= p_v[k - 1];
    end
    p[1]    <= nb;
    p_zz[1] <= s0_zz;
    for (int k = 2; k <= NS; k++) begin
      p[k]    <= p[k - 1];
      p_zz[k] <= p_zz[k - 1];
    end
    // forwards. A prim's blocks are distinct blocks, and a prim's first block moves a clock after it reached s0
    // (dq_go), so the block just ahead of any block is never on the same block: the writes since the z read that
    // can be are those in h 1 .. L when the block is at NS (sW, h 1 .. L - 1 now). Tag writes need none: a tag
    // prim's first block waits until no tag prim's block is in s1 .. sW, so its reads come after every write.
    mz[1] <= w_v && w.ispz && {w.r, w.bx} == {p[NS-1].r, p[NS-1].bx};
    for (int k = 2; k <= L; k++) mz[k] <= h_v[k - 1] && h_a[k - 1] == {p[NS-1].r, p[NS-1].bx};
  end

  assign zr_re = p_v[1] && p[1].ispz;
  assign zr_a  = {p[1].r, p[1].bx};

  // tag buffer
  logic         f_t, c_re, c_b, ev_w;
  logic [79:0]  f_rd;
  logic [3:0]   c_r;
  logic [639:0] c_rd;
  logic [7:0]   c_t;

  crl_isp_hsr_tbuf u_tb (
    .clk(clk), .rst(rst), .inv(s0_adv && s0_first && !s0_eot && dq_fr && nb.tc), .inv_b(dq_tgt),
    .f_re(p_v[NS-1] && p[NS-1].tc), .f_b(p[NS-1].tgt), .f_r(p[NS-1].r), .f_bx(p[NS-1].bx), .f_rd(f_rd), .f_t(f_t),
    .w_e(w_te), .w_b(w.tgt), .w_r(w.r), .w_bx(w.bx), .w_d(w_td),
    .c_re(c_re), .c_b(c_b), .c_r(c_r), .c_rd(c_rd), .c_t(c_t));

  // sZ: the depth test, the read data w/ the writes since the read forwarded (h 1 .. L: the block in sW is never
  // on the same block, see the forwards above)
  logic [191:0] zo;
  logic [7:0]   pass, rows, f, wm;
  for (genvar l = 0; l < 8; l++) begin : g_lane
    always_comb begin
      zo[24 * l +: 24] = zr_d[24 * l +: 24];
      for (int k = L; k >= 1; k--)
        if (mz[k] && h_wm[k][l]) zo[24 * l +: 24] = h_zz[k][24 * l +: 24];
    end
    crl_isp_hsr_zl u_zl (.f(p[NS].zf), .z(p_zz[NS][24 * l +: 24]), .b(zo[24 * l +: 24]), .pass(pass[l]));
    always_comb
      if (p[NS].ispz) begin
        rows[l] = p[NS].m[l] && p[NS].on[l >> 2] && pass[l];
        f[l]    = p[NS].m[l] && (!p[NS].early || pass[l]);
        wm[l]   = rows[l] && p[NS].zupd;
      end else begin
        rows[l] = p[NS].m[l] && p[NS].on[l >> 2];
        f[l]    = p[NS].m[l];
        wm[l]   = 1'b0;
      end
  end

  // ------------------------------------------------------------------------------------------------ sW
  always_ff @(posedge clk) begin
    if (rst) begin
      w_v  <= 1'b0;
      w_wm <= '0;
      for (int k = 1; k <= L; k++) begin
        h_v[k]  <= 1'b0;
        h_wm[k] <= '0;
      end
    end else begin
      w_v  <= p_v[NS];
      w_wm <= p_v[NS] ? wm : '0;
      h_v[1]  <= w_v && w.ispz;
      h_wm[1] <= w_wm;
      for (int k = 2; k <= L; k++) begin
        h_v[k]  <= h_v[k - 1];
        h_wm[k] <= h_wm[k - 1];
      end
    end
    w      <= p[NS];
    w_zz   <= p_zz[NS];
    w_rows <= rows;
    w_f    <= f;
    w_tb   <= f_t ? f_rd : '0;
    h_zz[1] <= w_zz;
    h_a[1]  <= {w.r, w.bx};
    for (int k = 2; k <= L; k++) begin
      h_zz[k] <= h_zz[k - 1];
      h_a[k]  <= h_a[k - 1];
    end
  end

  // the winners' tags: {fog bits of the quad, index, valid}; mdl_isp_prim's tfm
  for (genvar l = 0; l < 8; l++) begin : g_td
    localparam int j = (l & 3) >> 1;
    assign w_td[40 * (l >> 2) + 10 * (l & 3) +: 10] = w_rows[l] ?
        {w_f[5 + 2 * j], w_f[4 + 2 * j], w_f[1 + 2 * j], w_f[2 * j], w.b, 1'b1} :
        w_tb[40 * (l >> 2) + 10 * (l & 3) +: 10];
  end
  assign w_te = w_v && w.tc && w_rows != '0;
  assign zw_m = w_wm;
  assign zw_a = {w.r, w.bx};
  assign zw_d = w_zz;
  assign ev_w = ev;

  // ------------------------------------------------------------------------------------------------ cutter, queue
  logic         room, push;
  logic [159:0] sd, sq;

  crl_isp_hsr_cut u_cut (
    .clk(clk), .rst(rst), .rw_v(ev_w), .rw_b(w.tgt), .rw_i(w.b), .rw_rm(rm_cur), .rw_prim(w.prim),
    .rw_slot(w.slot), .cl(cl), .d_n(d_n), .d_ord(d_ord), .d_pez(d_pez), .d_eot(d_eot), .d_tile(d_tile),
    .done_v(done_v), .done_b(done_b), .act(cut_act), .ep(ep), .ep_tile(ep_tile), .ep_take(ep_take),
    .c_re(c_re), .c_b(c_b), .c_r(c_r), .c_rd(c_rd), .c_t(c_t), .room(room), .push(push), .sd(sd));

  crl_isp_hsr_spq #(.LG(SPANQ_LG), .PX(SPANQ_PX)) u_q (
    .clk(clk), .rst(rst), .push(push), .d(sd), .room(room), .o_v(sp_v), .o_rdy(sp_rdy), .o_d(sq));

  assign sp_pop = sp_v && sp_rdy;
  assign {sp_fm, sp_last_prim, sp_eot, sp_last_batch, sp_pez, sp_mask, sp_row, sp_tile, sp_slot, sp_prim} = sq[152:0];
endmodule
