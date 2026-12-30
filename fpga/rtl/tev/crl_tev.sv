// crl_tev: the TEV of r0 (docs/fpga/RTL.md 6.7): indirect bump alpha, the 16 stages with konst and swap tables, z
// texture and the alpha test, for the 4 pixels of a quad. Bit exact with mdl_tev_shade (fpga/model/mdl_tev.cpp) for a
// state from mdl_tev_setup; the coordinates are tex_addr's (RTL.md 4.7), the texels come in request order.
//
// In: the quad stream (RTL.md 4.6) into a quad FIFO (2^QLG); texels (4.7) into a texel FIFO (2^TLG words), tx_cr gives
// a word back a pulse (at most one a clock, tex_addr counts pulses) once the quad that read it leaves; the state port
// (4.2: TEVC and TEVK groups).
// Out: the PE input (4.8) without the fog factor, plus tile and zf (the fog's z: the z texture's when there is one,
// else gx_fog_z(zf, fm)). The mask out is m & sm & the alpha test.
//
// How: a barrel of 4 contexts, each issuing one stage every 4 clocks, so one stage a clock for LANES pixels
// (crl_tev_alu x LANES). LANES 4: a context is a quad, a quad of n stages takes n issue clocks. LANES 2
// (the default, about 1,900 ALMs less): a context is half a quad (pixels 0 1, then 2 3, both halves read the quad's texel
// words), a quad takes 2n, the quad FIFO takes a quad every 2 clocks (a half a row), half 0's results wait for half 1
// in t7. A stage is t0 issue, t1 stage words, t2 texel / colours / konst / swaps / bump, t3 register file and
// operands, t4-t6 crl_tev_alu, t7 the register write (from registers: the write data's fanout to the MLAB copies is
// the long route), alpha test, z texture, out. The next stage of a context reads its registers in t3, 4 clocks after
// its last one did, the clock that one's result is written: t3 takes it from the write registers (the bypass). The
// colour registers (4 x r g b a x 11 bits, LANES pixels) of every context and the state slots' initial ones are in
// one register file of MLAB copies (a port an operand), addressed (context or slot, register) by a per context
// written bit. A quad enters the first free context once all its texels are in the FIFO, and only when it ends after
// the quad before it (left: the clocks to that one's last issue), so quads leave in order. The whole pipe holds on
// en: the output register free and not a colour register word of the state port in the clock of a stage's register
// write (they share the register file's write port).
//
// Stall rules: the stream rules of RTL.md 3.2; a state slot's words come at least 3 clocks before a quad of that slot,
// and not while a quad of that slot is in the TEV (RTL.md 4.2).
// After polly2-rtl polly2-core/rtl/tsp/tsp_shade_v2_pp.sv (a rigid pipe on one enable).
(* multstyle = "logic" *)
module crl_tev #(
  parameter int LANES = 2,
  parameter int QLG   = 6,
  parameter int TLG   = 5,
  parameter int TYW   = 5   // tile y bits (RTL.md 4.3 , as isp_raster's)
) (
  input  logic          clk,
  input  logic          rst,
  // state port
  input  logic          bp_v,
  input  logic [1:0]    bp_slot,
  input  logic [31:0]   bp_d,
  // quad stream
  input  logic          q_v,
  output logic          q_rdy,
  input  logic [5:0]    q_prim,
  input  logic [1:0]    q_slot,
  input  logic [3:0]    q_qx,
  input  logic [3:0]    q_r,
  input  logic [4+TYW:0] q_tile,
  input  logic [3:0]    q_m,
  input  logic [3:0]    q_fm,
  input  logic [3:0]    q_sm,
  input  logic          q_pez,
  input  logic          q_eot,
  input  logic          q_lp,
  input  logic [95:0]   q_z,
  input  logic [143:0]  q_zf,
  input  logic [255:0]  q_clr,
  // texels
  input  logic          tx_v,
  output logic          tx_rdy,
  input  logic [127:0]  tx_d,
  output logic          tx_cr,
  // to the fog and the pe
  output logic          o_v,
  input  logic          o_rdy,
  output logic [5:0]    o_prim,
  output logic [1:0]    o_slot,
  output logic [3:0]    o_qx,
  output logic [3:0]    o_r,
  output logic [4+TYW:0] o_tile,
  output logic [3:0]    o_mask,
  output logic          o_pez,
  output logic          o_eot,
  output logic          o_lp,
  output logic [127:0]  o_c,
  output logic [95:0]   o_z,
  output logic [23:0]   o_zf,
  // RTL.md 4.16: no quad or texel in the FIFOs , the pipe or the output , no credit to give back
  output logic          idle
);
  localparam int QD = 1 << QLG, TD = 1 << TLG, H = 4 / LANES;
  genvar gv_p, gv_c, gv_l;
  generate
  if (LANES != 4 && LANES != 2) begin : g_lanes
    
`ifndef SYNTHESIS
    $error("crl_tev: LANES 4 (a quad a stage a clock) or 2 (half a quad)");
`endif

  end
  endgenerate

  logic en /*verilator public_flat_rd*/;

  // ------------------------------------------------------------------------------------------------ state port
  logic        bv;
  logic [1:0]  bs;
  logic [7:0]  ba;
  logic [23:0] bd;
  logic        w_creg;   // a colour register word (registered: it is in en)
  always_ff @(posedge clk) begin
    bv <= rst ? 1'b0 : bp_v;
    bs <= bp_slot;
    ba <= bp_d[31:24];
    bd <= bp_d[23:0];
    w_creg <= !rst && bp_v && bp_d[31:27] == 5'b11100 && !bp_d[23];
  end
  logic w_gen, w_ic, w_or, w_cc, w_ac, w_ks, w_kreg, w_at, w_zb, w_zf;
  assign w_gen  = bv && ba == 8'h00;
  assign w_ic   = bv && ba[7:4] == 4'h1;
  assign w_or   = bv && ba[7:3] == 5'b00101;
  assign w_cc   = bv && ba[7:5] == 3'b110 && !ba[0];
  assign w_ac   = bv && ba[7:5] == 3'b110 && ba[0];
  assign w_kreg = bv && ba[7:3] == 5'b11100 && bd[23];
  assign w_at   = bv && ba == 8'hF3;
  assign w_zb   = bv && ba == 8'hF4;
  assign w_zf   = bv && ba == 8'hF5;
  assign w_ks   = bv && ba >= 8'hF6 && ba <= 8'hFD;
  logic [2:0] kp;
  assign kp = ba[2:0] + 3'd2;

  // per slot: stages - 1 (and the stages , for the head's decode), indirect stages (0-4), the stages w/ a texture,
  // the plan length, alpha test, z texture
  logic [3:0]  sl_n1 [4];
  logic [4:0]  sl_n [4] /*verilator public_flat_rd*/;
  logic [2:0]  sl_ni [4];
  logic [15:0] sl_tm [4];
  logic [4:0]  sl_pl [4] /*verilator public_flat_rd*/;
  logic [23:0] sl_at [4], sl_zb [4];
  logic [1:0]  sl_zfmt [4], sl_zop [4];
  logic        pv, pv2;
  logic [1:0]  ps, ps2;
  logic [15:0] pm;
  always_ff @(posedge clk) begin
    if (w_gen) begin
      sl_n1[bs] <= bd[13:10];
      sl_n[bs]  <= {1'b0, bd[13:10]} + 5'd1;
      sl_ni[bs] <= bd[18:16] > 3'd4 ? 3'd4 : bd[18:16];
    end
    if (w_or) begin
      sl_tm[bs][{ba[2:0], 1'b0}] <= bd[6];
      sl_tm[bs][{ba[2:0], 1'b1}] <= bd[18];
    end
    if (w_at) sl_at[bs] <= bd;
    if (w_zb) sl_zb[bs] <= bd;
    if (w_zf) begin
      sl_zfmt[bs] <= bd[1:0];
      sl_zop[bs]  <= bd[3:2] == 2'd3 ? 2'd1 : bd[3:2];
    end
    // the plan length (tev_fetch_plan) of the slot written the clock before: its textured stages (pm) , then their
    // count + the indirect stages
    pv  <= rst ? 1'b0 : bv;
    ps  <= bs;
    pv2 <= rst ? 1'b0 : pv;
    ps2 <= ps;
    for (int i = 0; i < 16; i++) pm[i] <= sl_tm[ps][i] && 4'(i) <= sl_n1[ps];
    if (pv2) begin
      logic [4:0] c;
      c = {2'd0, sl_ni[ps2]};
      for (int i = 0; i < 16; i++) c = c + {4'd0, pm[i]};
      sl_pl[ps2] <= c;
    end
  end

  // stage words: colour / alpha op (BP_TEV_COLOR / ALPHA), bump (IND_CMD bs fmt bt), order (tex , channel) and ksel
  // (kc , ka) of a stage pair
  function automatic logic [3:0] ord(input logic [11:0] o);
    return {o[6], o[9:7] >= 3'd2 && o[9:7] <= 3'd4 ? 3'd0 : o[9:7]};
  endfunction
  logic [5:0]  rs_a;
  logic [4:0]  rs_p;
  logic [23:0] r_cc, r_ac;
  logic [5:0]  r_ic;
  logic [7:0]  r_or;
  logic [19:0] r_ks;
  crl_tev_lram #(.W(24), .D(64)) u_cc (
    .clk(clk), .we(w_cc), .wa({bs, ba[4:1]}), .wd(bd), .ra(rs_a), .rd(r_cc)
  );
  crl_tev_lram #(.W(24), .D(64)) u_ac (
    .clk(clk), .we(w_ac), .wa({bs, ba[4:1]}), .wd(bd), .ra(rs_a), .rd(r_ac)
  );
  crl_tev_lram #(.W(6), .D(64)) u_ic (
    .clk(clk), .we(w_ic), .wa({bs, ba[3:0]}), .wd({bd[8:7], bd[3:2], bd[1:0]}), .ra(rs_a), .rd(r_ic)
  );
  crl_tev_lram #(.W(8), .D(32)) u_or (
    .clk(clk), .we(w_or), .wa({bs, ba[2:0]}), .wd({ord(bd[23:12]), ord(bd[11:0])}), .ra(rs_p), .rd(r_or)
  );
  crl_tev_lram #(.W(20), .D(32)) u_ks (
    .clk(clk), .we(w_ks), .wa({bs, kp}), .wd(bd[23:4]), .ra(rs_p), .rd(r_ks)
  );
  // swap tables: table t's components 0 1 from KSEL 2t , 2 3 from KSEL 2t + 1 ; a read port for tswap , one for rswap
  logic [7:0] sw_ra;
  logic [7:0] sw_e, sw_o;
  crl_tev_lram #(.W(4), .D(16), .NR(2)) u_swe (
    .clk(clk), .we(w_ks && !kp[0]), .wa({bs, kp[2:1]}), .wd(bd[3:0]), .ra(sw_ra), .rd(sw_e)
  );
  crl_tev_lram #(.W(4), .D(16), .NR(2)) u_swo (
    .clk(clk), .we(w_ks && kp[0]), .wa({bs, kp[2:1]}), .wd(bd[3:0]), .ra(sw_ra), .rd(sw_o)
  );
  // konst registers: lo (r , a) , hi (b , g) ; a read port for kc , one for ka
  logic [7:0]  k_ra;
  logic [31:0] k_lo, k_hi;
  crl_tev_lram #(.W(16), .D(16), .NR(2)) u_klo (
    .clk(clk), .we(w_kreg && !ba[0]), .wa({bs, ba[2:1]}), .wd({bd[19:12], bd[7:0]}), .ra(k_ra), .rd(k_lo)
  );
  crl_tev_lram #(.W(16), .D(16), .NR(2)) u_khi (
    .clk(clk), .we(w_kreg && ba[0]), .wa({bs, ba[2:1]}), .wd({bd[19:12], bd[7:0]}), .ra(k_ra), .rd(k_hi)
  );

  // ------------------------------------------------------------------------------------------------ quad FIFO
  // meta (slot , sm) for the admission , colours (read in t1) , z / the fog's z / the rest (read in t4) ; entries leave
  // w/ the quad's last half (t7). zx: the fog's z when there is no z texture (gx_fog_z by sm w/ a z texture op , else
  // by fm) , else zf[GX_FZ_FLOOR] (the z texture's add)
  // LANES 2: a row a half (colours and z of its 2 pixels) , written in 2 clocks while the word waits on the port (q_rdy
  // only in the second: a quad every 2 clocks , the TEV's own rate)
  localparam int ZW = LANES * 24 + 24 + 6 + 2 + 4 + 4 + 5 + TYW + 4 + 4 + 3, CW = LANES * 64, QA = QLG + H - 1;
  // the quad word under the z: prim slot qx r tile m sm pez eot lp
  localparam int MT = 32 + TYW;
  logic [QLG:0] q_wp, q_ap, q_rp;
  logic         q_sp /*verilator public_flat_rd*/;
  logic         q_push, q_ph, q_we, q_hw;
  logic [QA-1:0] q_wa;
  assign q_push = q_v && q_rdy;
  generate
  if (H == 1) begin : g_qw1
    assign q_we = q_push;
    assign q_hw = 1'b0;
    assign q_wa = q_wp[QLG-1:0];
  end else begin : g_qw2
    assign q_we = q_v && (q_ph || q_sp);
    assign q_hw = q_ph;
    assign q_wa = {q_wp[QLG-1:0], q_ph};
  end
  endgenerate
  logic [CW-1:0]    q_cw;
  logic [LANES*24-1:0] q_zw;
  always_comb begin
    for (int l = 0; l < LANES; l++) begin
      logic [1:0] p;
      p = 2'(l) | (H == 1 ? 2'd0 : {q_hw, 1'b0});
      q_cw[l*32 +: 32]           = q_clr[p*32 +: 32];
      q_cw[(LANES + l)*32 +: 32] = q_clr[128 + p*32 +: 32];
      q_zw[l*24 +: 24]           = q_z[p*24 +: 24];
    end
  end
  // gx_fog_z's pixel for a mask
  function automatic logic [2:0] fzrep(input logic [3:0] m);
    case (m)
      4'd2, 4'd6, 4'd10, 4'd11: return 3'd1;
      4'd4, 4'd12, 4'd13: return 3'd2;
      4'd8, 4'd14: return 3'd3;
      4'd15: return 3'd4;
      default: return 3'd0;
    endcase
  endfunction
  logic        q_zt;
  logic [2:0]  q_fi;
  logic [23:0] q_zx;
  assign q_zt = sl_zop[q_slot] != 2'd0;
  assign q_fi = q_zt && q_sm != 4'd0 ? 3'd5 : fzrep(q_zt ? q_sm : q_fm);
  always_comb begin
    // by a case: sv2v's packed index is a multiply by 24
    case (q_fi)
      3'd0: q_zx = q_zf[0 +: 24];
      3'd1: q_zx = q_zf[24 +: 24];
      3'd2: q_zx = q_zf[48 +: 24];
      3'd3: q_zx = q_zf[72 +: 24];
      3'd4: q_zx = q_zf[96 +: 24];
      default: q_zx = q_zf[120 +: 24];
    endcase
  end
  logic [2*QLG-1:0] h_ra;
  logic [11:0]      h_rd;
  crl_tev_lram #(.W(6), .D(QD), .NR(2)) u_qm (
    .clk(clk), .we(q_push), .wa(q_wp[QLG-1:0]), .wd({q_slot, q_sm}), .ra(h_ra), .rd(h_rd)
  );
  logic          f_re1, f_re4;
  logic [QA-1:0] f_ra1, f_ra4;
  logic [CW-1:0] f_clr;
  logic [ZW-1:0] f_zm;
  crl_sdp #(.W(CW), .D(QD * H)) u_qc (
    .clk(clk), .we(q_we), .wa(q_wa), .wd(q_cw), .re(f_re1), .ra(f_ra1), .rd(f_clr)
  );
  crl_sdp #(.W(ZW), .D(QD * H)) u_qz (
    .clk(clk), .we(q_we), .wa(q_wa),
    .wd({q_zw, q_zx, q_prim, q_slot, q_qx, q_r, q_tile, q_m, q_sm, q_pez, q_eot, q_lp}), .re(f_re4), .ra(f_ra4),
    .rd(f_zm)
  );

  // ------------------------------------------------------------------------------------------------ texel FIFO
  // the words (read in t1) and a copy of the a b g bytes the bump reads (t2)
  logic [TLG:0] t_wp, t_ap, t_rp;
  logic         t_push;
  assign t_push = tx_v && tx_rdy;
  logic [95:0] tx_i;
  generate
  for (gv_p = 0; gv_p < 4; gv_p++) begin : g_ti
    assign tx_i[gv_p*24 +: 24] = tx_d[gv_p*32+8 +: 24];
  end
  endgenerate
  logic           x_re;
  logic [TLG-1:0] x_ra, i_ra;
  logic [127:0]   x_rd;
  logic [95:0]    i_rd;
  crl_sdp #(.W(128), .D(TD)) u_tx (
    .clk(clk), .we(t_push), .wa(t_wp[TLG-1:0]), .wd(tx_d), .re(x_re), .ra(x_ra), .rd(x_rd)
  );
  crl_tev_lram #(.W(96), .D(TD)) u_ti (
    .clk(clk), .we(t_push), .wa(t_wp[TLG-1:0]), .wd(tx_i), .ra(i_ra), .rd(i_rd)
  );

  // ------------------------------------------------------------------------------------------------ t0: issue
  // a context is a quad (LANES 4) or a half (LANES 2: pixels 0 1 , then 2 3 , both halves read the quad's texels)
  logic [1:0]     cs;
  logic [4:0]     c_rem [4];
  logic [3:0]     c_si [4];
  logic [1:0]     c_slot [4];
  logic           c_h [4];
  logic [QLG-1:0] c_fi [4];
  logic [TLG-1:0] c_tb [4], c_tc [4];
  logic [4:0]     c_pl [4];
  logic [7:0]     c_wr [4];
  // the head of the FIFO: the next quad (half hh) to enter , read at q_ap (an empty head) and q_ap + 1 (the next one
  // when the head's last half enters). busy , left and t_av (texels in the FIFO no context has taken) are
  // registered for the clock they are used in . left: the enabled clocks to the last issue of the quad (half) that
  // entered before , + 3 (held at 0-3 then); a quad of n stages issues its last in 4 (n - 1) clocks , after that one's
  // when n > left / 4 (never the same clock: that is the other's context , busy)
  logic [QLG:0]   q_ap1;
  logic           h_v /*verilator public_flat_rd*/;
  logic           hh, hl, take;
  logic [1:0]     h_slot;
  logic [4:0]     h_pl /*verilator public_flat_rd*/;
  logic [4:0]     h_n;
  logic           iss /*verilator public_flat_rd*/;
  logic           busy, adm;
  logic [5:0]     left;
  logic [TLG:0]   t_av /*verilator public_flat_rd*/;
  assign hl   = H == 1 || hh;
  assign adm  = !busy && h_v && t_av >= {{(TLG - 4){1'b0}}, h_pl} && h_n > {1'b0, left[5:2]};
  assign iss  = busy || adm;
  assign take = en && adm && hl;
  assign h_ra = {q_ap1[QLG-1:0], q_ap[QLG-1:0]};
  function automatic logic [11:0] hdec(input logic [5:0] m);
    return {m[5:4], m[3:0] != 4'd0 ? sl_n[m[5:4]] : 5'd1, m[3:0] != 4'd0 ? sl_pl[m[5:4]] : 5'd0};
  endfunction
  logic [11:0] hd0, hd1;
  assign hd0 = hdec(h_rd[5:0]);
  assign hd1 = hdec(h_rd[11:6]);
  logic [TLG:0] t_ap_n, t_b;
  assign t_ap_n = t_ap + (take ? {{(TLG - 4){1'b0}}, h_pl} : '0);
  assign t_b    = t_wp + {{TLG{1'b0}}, t_push} - t_ap;

  logic           s1_v, s1_last, s1_h;
  logic [1:0]     s1_ctx, s1_slot;
  logic [3:0]     s1_si;
  logic [QLG-1:0] s1_fi;
  logic [TLG-1:0] s1_tb, s1_ta;
  logic [4:0]     s1_pl;
  always_ff @(posedge clk) begin
    h_v                  <= !rst && (take ? q_ap1 != q_wp : q_ap != q_wp);
    {h_slot, h_n, h_pl}  <= take ? hd1 : hd0;
    t_av                 <= rst ? '0 : take ? t_b - {{(TLG - 4){1'b0}}, h_pl} : t_b;
    if (rst) begin
      cs    <= 2'd0;
      hh    <= 1'b0;
      q_ap  <= '0;
      q_ap1 <= {{QLG{1'b0}}, 1'b1};
      t_ap  <= '0;
      s1_v  <= 1'b0;
      busy  <= 1'b0;
      left  <= 6'd0;
      for (int i = 0; i < 4; i++) c_rem[i] <= 5'd0;
    end else if (en) begin
      cs     <= cs + 2'd1;
      busy   <= c_rem[cs + 2'd1] != 5'd0;
      if (adm) left <= {4'(h_n - 5'd1), 2'd2};
      else if (left[5:2] != 4'd0) left <= left - 6'd1;
      s1_v   <= iss;
      s1_ctx <= cs;
      if (busy) begin
        s1_slot   <= c_slot[cs];
        s1_si     <= c_si[cs];
        s1_last   <= c_rem[cs] == 5'd1;
        s1_h      <= c_h[cs];
        s1_fi     <= c_fi[cs];
        s1_tb     <= c_tb[cs];
        s1_ta     <= c_tc[cs];
        s1_pl     <= c_pl[cs];
        c_rem[cs] <= c_rem[cs] - 5'd1;
        c_si[cs]  <= c_si[cs] + 4'd1;
      end else begin
        s1_slot <= h_slot;
        s1_si   <= 4'd0;
        s1_last <= h_n == 5'd1;
        s1_h    <= hh;
        s1_fi   <= q_ap[QLG-1:0];
        s1_tb   <= t_ap[TLG-1:0];
        s1_ta   <= t_ap[TLG-1:0] + TLG'(sl_ni[h_slot]);
        s1_pl   <= h_pl;
        // a context without a quad takes the head's fields whether it enters or not: adm is in c_rem's data alone
        c_rem[cs]  <= adm ? h_n - 5'd1 : 5'd0;
        c_si[cs]   <= 4'd1;
        c_slot[cs] <= h_slot;
        c_h[cs]    <= hh;
        c_fi[cs]   <= q_ap[QLG-1:0];
        c_tb[cs]   <= t_ap[TLG-1:0];
        c_pl[cs]   <= h_pl;
      end
      if (adm) begin
        hh         <= !hl;
        if (hl) begin
          q_ap  <= q_ap1;
          q_ap1 <= q_ap1 + 1'b1;
          t_ap  <= t_ap_n;
        end
      end
    end
  end

  // ------------------------------------------------------------------------------------------------ t1: stage words
  assign rs_a  = {s1_slot, s1_si};
  assign rs_p  = {s1_slot, s1_si[3:1]};
  assign f_re1 = en;
  generate
  if (H == 1) begin : g_ra1
    assign f_ra1 = s1_fi;
  end else begin : g_ra2
    assign f_ra1 = {s1_fi, s1_h};
  end
  endgenerate
  assign x_re  = en;
  assign x_ra  = s1_ta;
  logic [3:0] s1_or;
  logic [9:0] s1_ks;
  assign s1_or = s1_si[0] ? r_or[7:4] : r_or[3:0];
  assign s1_ks = s1_si[0] ? r_ks[19:10] : r_ks[9:0];

  logic           s2_v, s2_last, s2_h, s2_tex, s2_iv;
  logic [1:0]     s2_ctx, s2_slot, s2_bs, s2_fmt;
  logic [2:0]     s2_chan;
  logic [23:0]    s2_cc, s2_ac;
  logic [4:0]     s2_kc, s2_ka, s2_pl;
  logic [QLG-1:0] s2_fi;
  logic [TLG-1:0] s2_ia;
  always_ff @(posedge clk) begin
    if (rst) s2_v <= 1'b0;
    else if (en) begin
      s2_v    <= s1_v;
      s2_ctx  <= s1_ctx;
      s2_slot <= s1_slot;
      s2_last <= s1_last;
      s2_h    <= s1_h;
      s2_fi   <= s1_fi;
      s2_pl   <= s1_pl;
      s2_cc   <= r_cc;
      s2_ac   <= r_ac;
      s2_tex  <= s1_or[3];
      s2_chan <= s1_or[2:0];
      s2_bs   <= r_ic[5:4];
      s2_fmt  <= r_ic[3:2];
      s2_iv   <= {1'b0, r_ic[1:0]} < sl_ni[s1_slot];
      s2_ia   <= s1_tb + TLG'(r_ic[1:0]);
      s2_kc   <= s1_ks[4:0];
      s2_ka   <= s1_ks[9:5];
      if (s1_v) c_tc[s1_ctx] <= s1_ta + TLG'(s1_or[3]);
    end
  end

  // ------------------------------------------------------------------------------------------------ t2: inputs
  // tex / ras (swapped) , the konst and constant operands , the operand selects , the z texture's texel
  assign i_ra  = s2_ia;
  assign sw_ra = {s2_slot, s2_ac[1:0], s2_slot, s2_ac[3:2]};
  assign k_ra  = {s2_slot, s2_ka[1:0], s2_slot, s2_kc[1:0]};
  logic [1:0] tsw [4], rsw [4];
  assign tsw[0] = sw_e[1:0];
  assign tsw[1] = sw_e[3:2];
  assign tsw[2] = sw_o[1:0];
  assign tsw[3] = sw_o[3:2];
  assign rsw[0] = sw_e[5:4];
  assign rsw[1] = sw_e[7:6];
  assign rsw[2] = sw_o[5:4];
  assign rsw[3] = sw_o[7:6];
  // konst rgba of the kc and ka registers
  logic [7:0] kcv [4], kav [4];
  assign kcv[0] = k_lo[7:0];
  assign kcv[3] = k_lo[15:8];
  assign kcv[2] = k_hi[7:0];
  assign kcv[1] = k_hi[15:8];
  assign kav[0] = k_lo[23:16];
  assign kav[3] = k_lo[31:24];
  assign kav[2] = k_hi[23:16];
  assign kav[1] = k_hi[31:24];
  function automatic logic [7:0] kfix(input logic [2:0] s);
    return s[2] ? 8'(9'd256 - {1'b0, s, 5'd0}) : 8'(8'd255 - {s, 5'd0});
  endfunction
  function automatic logic [23:0] zfmt(input logic [3:0][7:0] r, input logic [1:0] f);
    return f == 2'd0 ? {16'd0, r[3]} : f == 2'd1 ? {8'd0, r[3], r[0]} : {r[0], r[1], r[2]};
  endfunction
  logic [7:0] kc_c [3], ka_c;
  always_comb begin
    for (int c = 0; c < 3; c++)
      kc_c[c] = !s2_kc[4] && !s2_kc[3] ? kfix(s2_kc[2:0]) : !s2_kc[4] ? (s2_kc[2] ? kcv[c] : 8'd0)
              : kcv[s2_kc[3:2]];
    ka_c = !s2_ka[4] && !s2_ka[3] ? kfix(s2_ka[2:0]) : !s2_ka[4] ? 8'd0 : kav[s2_ka[3:2]];
  end

  logic                   s5_v, s5_last, s5_h, s6_v, s6_last, s6_h;
  logic                   s6_w;   // s6_v && !s6_last: a register write
  logic [1:0]             s5_ctx, s5_slot, s5_dc, s5_da, s6_ctx, s6_dc, s6_da;
  // the written bits of the context as t3 has them: with the write of the stage in t6 (nothing clears them meanwhile: a
  // quad enters a context only after its last stage left). Selected here: in t3 they were in front of the register file
  logic [7:0] wr2;
  always_comb begin
    wr2 = c_wr[s2_ctx];
    if (s6_w && s6_ctx == s2_ctx) begin
      wr2[{1'b0, s6_dc}] = 1'b1;
      wr2[{1'b1, s6_da}] = 1'b1;
    end
  end

  logic [LANES-1:0][3:0][7:0] s3_tex, s3_ras;
  logic [LANES-1:0][23:0]     s3_zt;
  logic [3:0][2:0][7:0]       s3_cst;
  logic [3:0][7:0]            s3_acst;
  logic [3:0][6:0]            s3_csel;
  logic [3:0][3:0]            s3_asel;
  logic [3:0][1:0]            s3_creg, s3_areg;
  logic [3:0]                 s3_hc, s3_hac, s3_haa;
  logic [3:0]                 s3_wc, s3_wac, s3_waa;  // the context has written the operand's register
  logic                       s3_v, s3_last, s3_h;
  logic [1:0]                 s3_ctx, s3_slot;
  logic [5:0]                 s3_opc, s3_opa;
  logic [1:0]                 s3_dc, s3_da;
  logic [4:0]                 s3_pl;
  logic [QLG-1:0]             s3_fi;
  always_ff @(posedge clk) begin
    if (rst) s3_v <= 1'b0;
    else if (en) begin
      s3_v    <= s2_v;
      s3_ctx  <= s2_ctx;
      s3_slot <= s2_slot;
      s3_last <= s2_last;
      s3_h    <= s2_h;
      s3_fi   <= s2_fi;
      s3_pl   <= s2_pl;
      s3_opc  <= s2_cc[21:16];
      s3_opa  <= s2_ac[21:16];
      s3_dc   <= s2_cc[23:22];
      s3_da   <= s2_ac[23:22];
      for (int l = 0; l < LANES; l++) begin
        logic [3:0][7:0] raw, clr;
        logic [7:0]      it, bump, bav;
        logic [1:0]      p;
        p    = 2'(l) | (H == 1 ? 2'd0 : {s2_h, 1'b0});
        raw  = s2_tex ? x_rd[p*32 +: 32] : 32'd0;
        clr  = f_clr[(s2_chan[0] ? LANES : 0)*32 + l*32 +: 32];
        // the bump alpha (ind_px): it a b g by bs , << 0 5 4 3 by fmt , 5 bits w/ fmt 0
        it   = !s2_iv ? 8'd0 : s2_bs == 2'd1 ? i_rd[p*24+16 +: 8] : s2_bs == 2'd2 ? i_rd[p*24+8 +: 8] : i_rd[p*24 +: 8];
        bump = s2_fmt == 2'd0 ? it & 8'hF8 : s2_fmt == 2'd1 ? it << 5 : s2_fmt == 2'd2 ? it << 4 : it << 3;
        if (s2_bs == 2'd0) bump = 8'd0;
        bav = s2_chan == 3'd5 ? bump : s2_chan == 3'd6 ? bump | bump >> 5 : 8'd0;
        for (int c = 0; c < 4; c++) begin
          s3_tex[l][c] <= raw[tsw[c]];
          s3_ras[l][c] <= s2_chan[2:1] == 2'd0 ? clr[rsw[c]] : bav;
        end
        s3_zt[l] <= zfmt(raw, sl_zfmt[s2_slot]);
      end
      for (int k = 0; k < 4; k++) begin
        logic [3:0] q;
        logic [2:0] qa;
        q  = s2_cc[15 - 4*k -: 4];
        qa = s2_ac[15 - 3*k -: 3];
        for (int c = 0; c < 3; c++)
          s3_cst[k][c] <= q == 4'd12 ? 8'd255 : q == 4'd13 ? 8'd128 : q == 4'd14 ? kc_c[c] : 8'd0;
        s3_acst[k] <= qa == 3'd6 ? ka_c : 8'd0;
        // reg c , reg a , tex c , tex a , ras c , ras a , constant
        s3_csel[k] <= {q[3:2] == 2'd3, q == 4'd11, q == 4'd10, q == 4'd9, q == 4'd8, !q[3] && q[0], !q[3] && !q[0]};
        s3_creg[k] <= q[2:1];
        // reg a , tex a , ras a , constant
        s3_asel[k] <= {qa[2:1] == 2'd3, qa == 3'd5, qa == 3'd4, !qa[2]};
        s3_areg[k] <= qa[1:0];
        // the bypass: the context's stage before is in t6 (4 clocks ahead) , its register in the write registers next
        s3_hc[k]   <= s6_w && s6_dc == q[2:1];
        s3_hac[k]  <= s6_w && s6_da == q[2:1];
        s3_haa[k]  <= s6_w && s6_da == qa[1:0];
        s3_wc[k]   <= wr2[{1'b0, q[2:1]}];
        s3_wac[k]  <= wr2[{1'b1, q[2:1]}];
        s3_waa[k]  <= wr2[{1'b1, qa[1:0]}];
      end
    end
  end

  // ------------------------------------------------------------------------------------------------ t3: registers
  // the register file: r g b a , each LANES pixels x (low 8 , high 3) ; address {init , context or slot , register} .
  // the stage's result (t6) writes a clock later from registers (w_*: the write data's fanout to the copies is the
  // long route) , so t3 takes the context's stage before from them (the bypass) ; the state port's colour registers
  // write the init half the same way
  localparam int LW = LANES * 8, HW = LANES * 3;
  function automatic logic [4:0] radr(input logic w, input logic [1:0] ctx, input logic [1:0] slot,
                                      input logic [1:0] r);
    return w ? {1'b0, ctx, r} : {1'b1, slot, r};
  endfunction
  logic [3:0][4:0] rf_ra_c, rf_ra_ac, rf_ra_aa;
  always_comb begin
    for (int k = 0; k < 4; k++) begin
      rf_ra_c[k]  = radr(s3_wc[k], s3_ctx, s3_slot, s3_creg[k]);
      rf_ra_ac[k] = radr(s3_wac[k], s3_ctx, s3_slot, s3_creg[k]);
      rf_ra_aa[k] = radr(s3_waa[k], s3_ctx, s3_slot, s3_areg[k]);
    end
  end
  logic          rf_we [4], w_we [4];
  logic [4:0]    rf_wa [4], w_wa [4];
  logic [LW-1:0] rf_wlo [4], w_lo [4];
  logic [HW-1:0] rf_whi [4], w_hi [4];
  logic w_st;
  always_ff @(posedge clk) begin
    w_st <= !rst && en && s6_w;
    for (int c = 0; c < 4; c++) begin
      w_we[c] <= !rst && rf_we[c];
      w_wa[c] <= rf_wa[c];
      w_lo[c] <= rf_wlo[c];
      w_hi[c] <= rf_whi[c];
    end
  end
  // colour components: ports 0-2 low (a b c) , 3 low + high (d)
  logic [2:0][3:0][LW-1:0] rc_lo, rm_lo;
  logic [2:0][HW-1:0]      rc_hi, rm_hi;
  generate
  for (gv_c = 0; gv_c < 3; gv_c++) begin : g_rc
    crl_tev_lram #(.W(LW), .D(32), .NR(4)) u_lo (
      .clk(clk), .we(w_we[gv_c]), .wa(w_wa[gv_c]), .wd(w_lo[gv_c]), .ra(rf_ra_c), .rd(rm_lo[gv_c])
    );
    crl_tev_lram #(.W(HW), .D(32)) u_hi (
      .clk(clk), .we(w_we[gv_c]), .wa(w_wa[gv_c]), .wd(w_hi[gv_c]), .ra(rf_ra_c[3]), .rd(rm_hi[gv_c])
    );
  end
  endgenerate
  // alpha: ports 0-3 for the colour operands , 4-7 for the alpha operands
  logic [7:0][LW-1:0] alo, am_lo;
  logic [HW-1:0]      ra_hi_c, ra_hi_a, am_hi_c, am_hi_a;
  crl_tev_lram #(.W(LW), .D(32), .NR(8)) u_alo (
    .clk(clk), .we(w_we[3]), .wa(w_wa[3]), .wd(w_lo[3]), .ra({rf_ra_aa, rf_ra_ac}), .rd(am_lo)
  );
  crl_tev_lram #(.W(HW), .D(32), .NR(2)) u_ahi (
    .clk(clk), .we(w_we[3]), .wa(w_wa[3]), .wd(w_hi[3]), .ra({rf_ra_aa[3], rf_ra_ac[3]}),
    .rd({am_hi_a, am_hi_c})
  );
  // the bypass (the state port's writes need none: no quad of the slot is in the pipe)
  always_comb begin
    for (int k = 0; k < 4; k++) begin
      for (int c = 0; c < 3; c++) rc_lo[c][k] = w_st && s3_hc[k] ? w_lo[c] : rm_lo[c][k];
      alo[k]     = w_st && s3_hac[k] ? w_lo[3] : am_lo[k];
      alo[4 + k] = w_st && s3_haa[k] ? w_lo[3] : am_lo[4 + k];
    end
    for (int c = 0; c < 3; c++) rc_hi[c] = w_st && s3_hc[3] ? w_hi[c] : rm_hi[c];
    ra_hi_c = w_st && s3_hac[3] ? w_hi[3] : am_hi_c;
    ra_hi_a = w_st && s3_haa[3] ? w_hi[3] : am_hi_a;
  end

  // operands: a b c 8 bits , d 11 signed ; [lane][component]
  logic [LANES-1:0][3:0][7:0]  s4_a, s4_b, s4_c;
  logic [LANES-1:0][3:0][10:0] s4_d;
  logic                        s4_v, s4_last, s4_h;
  logic [1:0]                  s4_ctx, s4_slot, s4_dc, s4_da;
  logic [4:0]                  s4_pl;
  logic [QLG-1:0]              s4_fi;
  logic [LANES-1:0][23:0]      s4_zt;
  always_ff @(posedge clk) begin
    if (rst) s4_v <= 1'b0;
    else if (en) begin
      s4_v    <= s3_v;
      s4_ctx  <= s3_ctx;
      s4_slot <= s3_slot;
      s4_last <= s3_last;
      s4_h    <= s3_h;
      s4_fi   <= s3_fi;
      s4_pl   <= s3_pl;
      s4_dc   <= s3_dc;
      s4_da   <= s3_da;
      for (int l = 0; l < LANES; l++) begin
        // the z texture's texel + bias
        s4_zt[l] <= s3_zt[l] + sl_zb[s3_slot];
        for (int k = 0; k < 4; k++) begin
          logic [10:0] v;
          logic [6:0]  s;
          logic [3:0]  sa;
          logic [10:0] r;
          // colour
          for (int c = 0; c < 3; c++) begin
            logic [10:0] rc, ra;
            s  = s3_csel[k];
            rc = k == 3 ? {rc_hi[c][l*3 +: 3], rc_lo[c][3][l*8 +: 8]} : {3'd0, rc_lo[c][k][l*8 +: 8]};
            ra = k == 3 ? {ra_hi_c[l*3 +: 3], alo[3][l*8 +: 8]} : {3'd0, alo[k][l*8 +: 8]};
            v  = (s[0] ? rc : 11'd0) | (s[1] ? ra : 11'd0) | (s[2] ? {3'd0, s3_tex[l][c]} : 11'd0)
               | (s[3] ? {3'd0, s3_tex[l][3]} : 11'd0) | (s[4] ? {3'd0, s3_ras[l][c]} : 11'd0)
               | (s[5] ? {3'd0, s3_ras[l][3]} : 11'd0) | (s[6] ? {3'd0, s3_cst[k][c]} : 11'd0);
            case (k)
              0: s4_a[l][c] <= v[7:0];
              1: s4_b[l][c] <= v[7:0];
              2: s4_c[l][c] <= v[7:0];
              default: s4_d[l][c] <= v;
            endcase
          end
          // alpha
          sa = s3_asel[k];
          r  = k == 3 ? {ra_hi_a[l*3 +: 3], alo[7][l*8 +: 8]} : {3'd0, alo[4 + k][l*8 +: 8]};
          v  = (sa[0] ? r : 11'd0) | (sa[1] ? {3'd0, s3_tex[l][3]} : 11'd0) | (sa[2] ? {3'd0, s3_ras[l][3]} : 11'd0)
             | (sa[3] ? {3'd0, s3_acst[k]} : 11'd0);
          case (k)
            0: s4_a[l][3] <= v[7:0];
            1: s4_b[l][3] <= v[7:0];
            2: s4_c[l][3] <= v[7:0];
            default: s4_d[l][3] <= v;
          endcase
        end
      end
    end
  end

  // ------------------------------------------------------------------------------------------------ t4-t6: alu
  logic [LANES-1:0][3:0][10:0] res;
  generate
  for (gv_l = 0; gv_l < LANES; gv_l++) begin : g_alu
    crl_tev_alu u_alu (
      .clk(clk), .en(en), .a(s4_a[gv_l]), .b(s4_b[gv_l]), .c(s4_c[gv_l]), .d(s4_d[gv_l]), .op3c(s3_opc),
      .op3a(s3_opa), .res(res[gv_l])
    );
  end
  endgenerate
  assign f_re4 = en;
  generate
  if (H == 1) begin : g_ra41
    assign f_ra4 = s4_fi;
  end else begin : g_ra42
    assign f_ra4 = {s4_fi, s4_h};
  end
  endgenerate

  logic [4:0]             s5_pl, s6_pl;
  logic [LANES-1:0][23:0] s5_zt;
  // t5: the z texture's sums (24 bits , they wrap) w/ the quad's z ; zq: the fog's , the covered (sm) pixels only (bit
  // 24 set for the others: the minimum skips them)
  logic [LANES*24-1:0]    z5;
  logic [23:0]            zx5;
  logic [3:0]             sm5;
  logic                   za5, zo1;
  logic [LANES-1:0][23:0] zo5;
  logic [LANES-1:0][24:0] zq5;
  assign {z5, zx5} = f_zm[ZW-1 -: LANES*24+24];
  assign sm5       = f_zm[6:3];
  assign za5       = sl_zop[s5_slot] != 2'd0 && sm5 != 4'd0;
  assign zo1       = sl_zop[s5_slot] == 2'd1;
  always_comb begin
    for (int l = 0; l < LANES; l++) begin
      logic [1:0]  p;
      logic [23:0] z;
      p      = 2'(l) | (H == 1 ? 2'd0 : {s5_h, 1'b0});
      z      = z5[l*24 +: 24];
      zo5[l] = za5 ? s5_zt[l] + (zo1 ? z : 24'd0) : z;
      zq5[l] = {!sm5[p], s5_zt[l] + (zo1 ? zx5 : 24'd0)};
    end
  end
  logic [LANES-1:0][23:0] s6_zo;
  logic [LANES-1:0][24:0] s6_zq;
  logic [23:0]            s6_zx;
  logic                   s6_za;
  logic [MT-1:0]      s6_mt;
  always_ff @(posedge clk) begin
    if (rst) begin
      s5_v <= 1'b0;
      s6_v <= 1'b0;
      s6_w <= 1'b0;
    end else if (en) begin
      s5_v    <= s4_v;
      s5_ctx  <= s4_ctx;
      s5_slot <= s4_slot;
      s5_last <= s4_last;
      s5_h    <= s4_h;
      s5_pl   <= s4_pl;
      s5_dc   <= s4_dc;
      s5_da   <= s4_da;
      s5_zt   <= s4_zt;
      s6_v    <= s5_v;
      s6_w    <= s5_v && !s5_last;
      s6_ctx  <= s5_ctx;
      s6_last <= s5_last;
      s6_h    <= s5_h;
      s6_pl   <= s5_pl;
      s6_dc   <= s5_dc;
      s6_da   <= s5_da;
      s6_zo   <= zo5;
      s6_zq   <= zq5;
      s6_zx   <= zx5;
      s6_za   <= za5;
      s6_mt   <= f_zm[MT-1:0];
    end
  end

  // t6: the register write data (written in t7 from w_*; not for a quad's last stage: nothing reads it) , the
  // written bits
  always_comb begin
    for (int c = 0; c < 4; c++) begin
      logic [10:0] v;
      rf_we[c] = en && s6_w;
      rf_wa[c] = {1'b0, s6_ctx, c < 3 ? s6_dc : s6_da};
      for (int l = 0; l < LANES; l++) begin
        rf_wlo[c][l*8 +: 8] = res[l][c][7:0];
        rf_whi[c][l*3 +: 3] = res[l][c][10:8];
      end
      // the state port's colour registers: lo r a , hi b g
      v = c == 0 || c == 2 ? bd[10:0] : bd[22:12];
      if (w_creg) begin
        rf_we[c]  = ba[0] ? c == 1 || c == 2 : c == 0 || c == 3;
        rf_wa[c]  = {1'b1, bs, ba[2:1]};
        rf_wlo[c] = {LANES{v[7:0]}};
        rf_whi[c] = {LANES{v[10:8]}};
      end
    end
  end
  // a context's written bits: set by its stages (t6) , cleared when a quad enters it (t0 , never the context in t6)
  always_ff @(posedge clk) begin
    if (en && s6_w) begin
      c_wr[s6_ctx][{1'b0, s6_dc}] <= 1'b1;
      c_wr[s6_ctx][{1'b1, s6_da}] <= 1'b1;
    end
    if (en && adm) c_wr[cs] <= 8'd0;
  end

  localparam int NP = LANES > 1 ? LANES / 2 : 1;
  logic [LANES-1:0][3:0][7:0] s7_c;
  logic [LANES-1:0][23:0]     s7_zo;
  logic [NP-1:0][24:0]        s7_zq;
  logic [23:0]                s7_zx;
  logic                       s7_v, s7_h, s7_za;
  logic [4:0]                 s7_pl;
  logic [MT-1:0]          s7_mt;
  always_ff @(posedge clk) begin
    if (rst) s7_v <= 1'b0;
    else if (en) begin
      s7_v  <= s6_v && s6_last;
      s7_h  <= s6_h;
      s7_pl <= s6_pl;
      s7_zo <= s6_zo;
      for (int i = 0; i < NP; i++) s7_zq[i] <= s6_zq[2*i] < s6_zq[2*i+1] ? s6_zq[2*i] : s6_zq[2*i+1];
      s7_zx <= s6_zx;
      s7_za <= s6_za;
      s7_mt <= s6_mt;
      for (int l = 0; l < LANES; l++)
        for (int c = 0; c < 4; c++) s7_c[l][c] <= res[l][c][7:0];
    end
  end

  // ------------------------------------------------------------------------------------------------ t7: out
  // the alpha test , the fog's z ; LANES 2: the first half waits in acc for the second
  logic [1:0]  m_slot;
  logic [3:0]  m_m, m_sm;
  assign m_slot = s7_mt[MT-7:MT-8];
  assign m_m    = s7_mt[10:7];
  assign m_sm   = s7_mt[6:3];
  logic [23:0] at;
  assign at = sl_at[m_slot];
  function automatic logic atest(input logic [2:0] o, input logic [7:0] a, input logic [7:0] r);
    return (o[0] && a < r) || (o[1] && a == r) || (o[2] && a > r);
  endfunction
  logic [LANES-1:0]      ok;
  logic [LANES*32-1:0]   cc;
  logic [LANES*24-1:0]   zz;
  logic [24:0]           zq0, zq1, zm;
  always_comb begin
    for (int l = 0; l < LANES; l++) begin
      logic t0, t1;
      t0    = atest(at[18:16], s7_c[l][3], at[7:0]);
      t1    = atest(at[21:19], s7_c[l][3], at[15:8]);
      ok[l] = at[23:22] == 2'd0 ? t0 && t1 : at[23:22] == 2'd1 ? t0 || t1 : at[23:22] == 2'd2 ? t0 != t1 : t0 == t1;
      cc[l*32 +: 32] = s7_c[l];
      zz[l*24 +: 24] = s7_zo[l];
    end
  end
  logic                h_ok;
  logic [LANES*32-1:0] h_c;
  logic [LANES*24-1:0] h_z;
  logic [24:0]         h_zq;
  logic [LANES-1:0]    h_okm;
  assign zq0 = H == 1 ? s7_zq[0] : h_zq;
  assign zq1 = s7_zq[NP-1];
  assign zm  = zq0 < zq1 ? zq0 : zq1;
  logic [3:0]   okq;
  logic [127:0] cq;
  logic [95:0]  zq;
  generate
  if (H == 1) begin : g_h1
    assign okq = ok;
    assign cq  = cc;
    assign zq  = zz;
  end else begin : g_h2
    assign okq = {ok, h_okm};
    assign cq  = {cc, h_c};
    assign zq  = {zz, h_z};
  end
  endgenerate
  always_ff @(posedge clk) begin
    if (en && s7_v && !s7_h) begin
      h_okm <= ok;
      h_c   <= cc;
      h_z   <= zz;
      h_zq  <= s7_zq[0];
    end
  end
  assign h_ok = H == 1 || s7_h;
  // the PE input: prim slot qx r tile , mask , pez eot lp , colours , z , zf
  always_ff @(posedge clk) begin
    if (rst) o_v <= 1'b0;
    else if (en) begin
      o_v <= s7_v && h_ok;
      {o_prim, o_slot, o_qx, o_r, o_tile} <= s7_mt[MT-1:11];
      o_mask                              <= m_m & m_sm & okq;
      {o_pez, o_eot, o_lp}                <= s7_mt[2:0];
      o_c                                 <= cq;
      o_z                                 <= zq;
      o_zf                                <= s7_za ? zm[23:0] : s7_zx;
    end else if (o_rdy) o_v <= 1'b0;
  end
  // credits and the FIFOs' tails (w/ the quad's last half): a retired quad's words (cr_n , a clock later) go to cr_p ,
  // which gives one back a clock (the FIFO's own tail moves at once: tx_rdy never waits on cr_p)
  logic         rt;
  logic [4:0]   cr_n;
  logic [TLG:0] cr_p;
  assign rt = en && s7_v && h_ok;
  always_ff @(posedge clk) begin
    if (rst) begin
      tx_cr <= 1'b0;
      cr_n  <= '0;
      cr_p  <= '0;
      q_rp  <= '0;
      t_rp  <= '0;
    end else begin
      tx_cr <= cr_p != '0;
      cr_n  <= rt ? s7_pl : 5'd0;
      cr_p  <= cr_p - {{TLG{1'b0}}, cr_p != '0} + {{(TLG - 4){1'b0}}, cr_n};
      if (rt) begin
        q_rp <= q_rp + 1'b1;
        t_rp <= t_rp + {{(TLG - 4){1'b0}}, s7_pl};
      end
    end
  end
  always_ff @(posedge clk) begin
    if (rst) begin
      q_wp   <= '0;
      t_wp   <= '0;
      q_rdy  <= 1'b0;
      q_sp   <= 1'b0;
      q_ph   <= 1'b0;
      tx_rdy <= 1'b0;
    end else begin
      logic [QLG:0] qw, qr;
      logic [TLG:0] tw, tr;
      qw = q_wp + {{QLG{1'b0}}, q_push};
      qr = q_rp + {{QLG{1'b0}}, rt};
      tw = t_wp + {{TLG{1'b0}}, t_push};
      tr = t_rp + (rt ? {{(TLG - 4){1'b0}}, s7_pl} : '0);
      q_wp   <= qw;
      t_wp   <= tw;
      q_sp   <= qw - qr < (QLG + 1)'(QD);
      q_ph   <= H != 1 && !q_ph && q_v && q_sp;
      q_rdy  <= H == 1 ? qw - qr < (QLG + 1)'(QD) : !q_ph && q_v && q_sp;
      tx_rdy <= tw - tr < (TLG + 1)'(TD);
    end
  end

  assign idle = q_wp == q_rp && t_wp == t_rp && !o_v && cr_n == 5'd0 && cr_p == '0 && !tx_cr;

  // the pipe moves when the out word is free or taken , and not when a colour register word takes the write port from
  // a stage's result
  assign en = (!o_v || o_rdy) && !(w_creg && s6_w);

`ifndef SYNTHESIS
  // the written bits selected in t2 are those of t3
  always_ff @(posedge clk)
    if (!rst && en && s3_v)
      for (int k = 0; k < 4; k++)
        if (s3_wc[k] != c_wr[s3_ctx][{1'b0, s3_creg[k]}] || s3_wac[k] != c_wr[s3_ctx][{1'b1, s3_creg[k]}] ||
            s3_waa[k] != c_wr[s3_ctx][{1'b1, s3_areg[k]}])
          $error("crl_tev: a context's written bits changed between t2 and t3");
`endif
endmodule
