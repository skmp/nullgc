// crl_pe4: the r0 pixel engine (docs/fpga/RTL.md 6.8), a quad a clock in 4 lanes, and its two ping-pong tile
// buffers (crl_pe4_buf). The bits of the C model: the late-z part of mdl_tsp_span (z16 mask, the test on the alpha
// test survivors, ZUPD) and mdl_pe_px (fog blend, blend / logic op, dst alpha, dither, format encode, WMASK merge),
// fpga/model/mdl_tsp.cpp; crl_pe.sv is the one-pixel reference.
//
// In: the PE input (RTL.md 4.8): a quad (qx, r) of the render tile, its mask after the alpha test, rgba (r low) and z
// of each pixel i (x = 2 qx + (i & 1), y = 2 r + (i >> 1)), the fog factor (0..256), pez, lp (the last quad of the
// prim: last_prim of its last span, on the span's last quad; a quad the alpha test empties still comes), eot. The
// state port (4.2):
// BP 0x40 ZMODE, 0x41 BLEND, 0x42 CONST_ALPHA, 0x43 PE_CTRL, 0xF2 FOG_COLOR and the header's WMASK (bp_h), per state
// slot (4, read by the quad's slot as it is taken; the cp writes a slot no quad in flight uses). Tile commands (tc_*):
// BEGIN clears the other buffer's dirty bits and fills its planes tc_cc / tc_zc with tc_cv / tc_zv (256 clocks, busy);
// SWAP makes the other buffer the render buffer once the render tile's eot quad is written (the input takes nothing
// between an eot and the SWAP; after reset the render buffer is free, as after an eot).
//
// Pipeline, a quad a clock, 7 stages; the lanes are in colour bank order (lane k: pixel k ^ 2 (qx & 1), crl_pe4_buf):
//   F   the quad as taken, its state slot's registers; the fog products (fog colour - s) f
//   A   s + the fog products' bits 15-8 + bit 7. The quad leaves A with its tile buffer reads (colour, and z when pez)
//       unless a quad in B, X, C, S or D writes one of its pixels
//   B   the reads; late z; the colour word decoded
//   X   z written (registered in B: the compare does not reach the bank's address / write mux); the colour word in a
//       register, decoded (the M10K's 2.5 ns and the factors in one clock missed 100 MHz); the blend factors
//   C   the products s sf, d df; the logic op (or copy) from its truth table
//   S   their sum, saturated, or the logic op; dst alpha
//   D   dither, encode, WMASK merge; the colour written at the end of D
// A quad with a pixel that a quad in B, X, C, S or D writes waits in A (1 to 5 clocks): a pixel's blend takes 5 stages
// (crl_pe does it in one at 27 LUT levels), so the next quad on that pixel needs its result. z is written in X, so
// the wait covers it too. A hot pixel takes a quad every 6 clocks; fpga/sim/pe's pe_sim prints what a back to back
// input would wait on the vectors (RTL.md 6.8).
//
// The reads see the writes of earlier clocks only (no forward): a quad in D writes before the next one leaves A.
// The z port (4.5) reads / writes buffer zb for isp_hsr. The late-z drain (COMMANDS.md 6.4): pez_rn counts the PEZ
// prims retired (their lp quad's z written, at the end of X), mod 1024; isp_hsr counts the PEZ prims it emits and
// uses the render buffer's z only when the two are equal (the prims in tsp_att, the tev's quad fifo and here are
// all counted). The other buffer is the cp's to sequence: store reads, BEGIN, the load, then isp_hsr's tile; uses
// that overlap (the z port during a z clear or a tb z access, tb during a clear) are protocol errors, which the
// simulation asserts (no grant: the buffer muxes give the pe, then the clear, priority). tb_* reads / writes the
// other buffer (4.9), 128 bits a clock, TB_LAT 2; tb_cw / tb_zw are its dirty bits.
// After polly2-rtl polly2-core/rtl/tsp/tsp_blend.sv (factor select, then the products) and r8 rtl/v1/tsp/p2_pp_blend.sv
// (the read as a point enters, the write after; its P10 forward is this module's wait, the blend being 5 stages).
(* multstyle = "logic" *)
module crl_pe4
  import crl_pe4_pkg::*;
#(
  parameter int LANES = 4
) (
  input  logic              clk,
  input  logic              rst,
  // the PE input (tev + fog)
  input  logic              in_v,
  output logic              in_rdy,
  input  logic [5:0]        in_prim,
  input  logic [1:0]        in_slot,
  input  logic [3:0]        in_qx,
  input  logic [3:0]        in_r,
  input  logic [3:0]        in_m,
  input  logic [127:0]      in_c,     // pixel i at [32 i +: 32], r [7:0] .. a [31:24]
  input  logic [95:0]       in_z,     // pixel i at [24 i +: 24]
  input  logic [8:0]        in_f,
  input  logic              in_pez,
  input  logic              in_lp,
  input  logic              in_eot,
  // the state port
  input  logic              bp_v,
  input  logic              bp_h,
  input  logic [1:0]        bp_slot,
  input  logic [31:0]       bp_d,
  input  logic [23:0]       st_wmask,
  // tile commands
  input  logic              tc_v,
  output logic              tc_rdy,
  input  logic              tc_swap,  // 0 BEGIN, 1 SWAP
  input  logic              tc_cc,
  input  logic              tc_zc,
  input  logic [23:0]       tc_cv,
  input  logic [23:0]       tc_zv,
  output logic              rb,       // the render buffer
  output logic              busy,     // a clear runs
  // the z port
  input  logic              zb,
  input  logic              zr_re,
  input  logic [6:0]        zr_a,
  output logic [7:0][23:0]  zr_d,
  input  logic [7:0]        zw_m,
  input  logic [6:0]        zw_a,
  input  logic [7:0][23:0]  zw_d,
  output logic [9:0]        pez_rn,   // PEZ prims retired, mod 1024
  // the other buffer
  input  logic              tb_re,
  input  logic              tb_we,
  input  logic              tb_z,
  input  logic [7:0]        tb_a,
  input  logic [127:0]      tb_wd,
  output logic [127:0]      tb_rd,
  output logic              tb_cw,
  output logic              tb_zw,
  output logic              idle      // RTL.md 4.16: no quad in F .. D , no clear
);
  // LANES is the quad: the pe input is a quad a word (RTL.md 4.8); other widths are not built
  generate
  if (LANES != 4) begin : g_lanes
    
`ifndef SYNTHESIS
    $error("crl_pe4: LANES 4 only (a quad a clock)");
`endif

  end
  endgenerate

  // ------------------------------------------------------------------------------------------------ state slots
  // a field a memory of 4 words (MLAB or registers), written by the state port, read as a quad is taken
  logic [3:0]  m_zm [4];   // zfunc, zupd
  logic [12:0] m_bm [4];   // blend, logic, dither, df, sf, lop
  logic [8:0]  m_ca [4];   // dsta, dsta_v
  logic [2:0]  m_fmt [4];
  logic [23:0] m_fc [4];
  logic [23:0] m_wm [4];
  always_ff @(posedge clk)
    if (bp_v) begin
      if (bp_h) m_wm[bp_slot] <= st_wmask;
      else
        case (bp_d[31:24])
          8'h40: m_zm[bp_slot] <= bp_d[4:1];
          8'h41: m_bm[bp_slot] <= {bp_d[15:12], bp_d[10:8], bp_d[7:5], bp_d[2:0]};
          8'h42: m_ca[bp_slot] <= bp_d[8:0];
          8'h43: m_fmt[bp_slot] <= bp_d[2:0];
          8'hF2: m_fc[bp_slot] <= bp_d[23:0];
          default: ;
        endcase
    end

  // the per quad state, as it moves down the stages
  typedef struct packed {
    logic [2:0]  fmt, zf, sf, df;
    logic        zu, bl, di, da;
    logic [3:0]  lt;     // the logic op's (or the copy's) truth table by {s, d}
    logic [7:0]  dav;
    logic [23:0] wm;
  } st_t;

  // ------------------------------------------------------------------------------------------------ F
  logic             f_v, f_pez, f_lp, f_adv, held, take;
  logic [7:0]       f_k;               // r, qx
  logic [3:0]       f_m;
  logic [3:0][31:0] f_c;
  logic [3:0][23:0] f_z;               // z16 masked
  logic             f_f8;              // the fog factor is 256
  // its low bits , a copy a product: the DSP blocks' own input registers (one word for the 12 lands in the fog fifo's M10K
  // instead , a long way from the blocks)
  (* dont_merge *) logic [3:0][2:0][7:0] f_f;
  logic [3:0][2:0][8:0] f_df;          // fog colour - s
  (* preserve *) st_t f_st;            // else quartus starts its shift register ram here , tsp_att's path right into it

  logic             a_v, a_adv, a_hz;
  logic             b_v, x_v, c_v, s_v, d_v;
  logic [7:0]       a_k, b_k, x_k, c_k, s_k, d_k;
  logic [3:0]       a_m, b_m, x_pm, c_pm, s_pm, d_pm;

  assign f_adv  = f_v && (!a_v || a_adv);
  assign in_rdy = !held && (!f_v || f_adv);
  assign take   = in_v && in_rdy;

  logic [2:0]  i_fmt;
  logic [12:0] i_bm;
  logic [3:0]  i_zm;
  logic [8:0]  i_ca;
  logic [1:0]  i_r;
  assign i_fmt = m_fmt[in_slot];
  assign i_bm  = m_bm[in_slot];
  assign i_zm  = m_zm[in_slot];
  assign i_ca  = m_ca[in_slot];
  assign i_r   = {in_qx[0], 1'b0};

  // the logic op's truth table (copy s without one)
  logic [3:0] i_lt;
  always_comb
    for (int j = 0; j < 4; j++) begin
      logic [7:0] l;
      l       = lop8(i_bm[1] ? i_bm[12:9] : 4'd3, {8{j[1]}}, {8{j[0]}});
      i_lt[j] = l[0];
    end

  // lane k: pixel k ^ 2 (qx & 1); z16 masks z
  logic [3:0]       i_m;
  logic [3:0][31:0] i_c;
  logic [3:0][23:0] i_z;
  logic [3:0][2:0][8:0] i_df;
  logic [23:0]      i_fc;
  assign i_fc = m_fc[in_slot];
  always_comb
    for (int k = 0; k < 4; k++) begin
      logic [1:0] j;
      j      = 2'(k) ^ i_r;
      i_m[k] = in_m[j];
      i_c[k] = in_c[32 * j +: 32];
      i_z[k] = {in_z[24 * j + 8 +: 16], i_fmt == 3'd2 ? 8'd0 : in_z[24 * j +: 8]};
      for (int c = 0; c < 3; c++) i_df[k][c] = {1'b0, i_fc[16 - 8 * c +: 8]} - {1'b0, i_c[k][8 * c +: 8]};
    end

  always_ff @(posedge clk) begin
    if (take) begin
      f_k   <= {in_r, in_qx};
      f_f8  <= in_f[8];
      f_f   <= {12{in_f[7:0]}};
      f_pez <= in_pez;
      f_lp  <= in_pez && in_lp;
      f_m <= i_m;
      f_c <= i_c;
      f_z <= i_z;
      f_df     <= i_df;
      f_st.fmt <= i_fmt;
      f_st.zf  <= i_zm[2:0];
      f_st.zu  <= i_zm[3];
      f_st.bl  <= i_bm[0];
      f_st.di  <= i_bm[2] && (i_fmt == 3'd1 || i_fmt == 3'd2);
      f_st.df  <= i_bm[5:3];
      f_st.sf  <= i_bm[8:6];
      f_st.lt  <= i_lt;
      f_st.da  <= i_ca[8];
      f_st.dav <= i_ca[7:0];
      f_st.wm  <= m_wm[in_slot];
    end
    if (rst) f_v <= 1'b0;
    else if (take) f_v <= 1'b1;
    else if (f_adv) f_v <= 1'b0;
  end

  // the fog products (fog colour - s) f, bits 15-7: s + ((..) + 128 >> 8) is s + bits 15-8 + bit 7 (a 16 bit sum: the
  // model's cuts(.., 16) >> 8, of which the 8 bit add to s keeps 8 bits). f is 0..256: f 256 is a shift, its other
  // bits 0. The 8 bit products of the unit , these and the blend's , go in DSP blocks (the mark on their own nets : the
  // module's other arithmetic stays logic)
  (* multstyle = "dsp" *) logic [3:0][2:0][16:0] f_pr;
  logic [3:0][2:0][8:0] f_fp;
  always_comb
    for (int k = 0; k < 4; k++)
      for (int c = 0; c < 3; c++) begin
        logic [16:0] p;
        f_pr[k][c] = 17'($signed(f_df[k][c]) * $signed({1'b0, f_f[k][c]}));
        p = f_pr[k][c] | (f_f8 ? 17'($signed(f_df[k][c])) << 8 : 17'd0);
        f_fp[k][c] = p[15:7];
      end

  // ------------------------------------------------------------------------------------------------ A
  logic                 a_pez, a_lp;
  logic [3:0][31:0]     a_c;
  logic [3:0][2:0][8:0] a_fp;
  logic [3:0][23:0]     a_z;
  st_t                  a_st;
  always_ff @(posedge clk) begin
    if (f_adv) begin
      a_k   <= f_k;
      a_m   <= f_m;
      a_pez <= f_pez;
      a_lp  <= f_lp;
      a_c   <= f_c;
      a_fp  <= f_fp;
      a_z   <= f_z;
      a_st  <= f_st;
    end
    if (rst) a_v <= 1'b0;
    else if (f_adv) a_v <= 1'b1;
    else if (a_adv) a_v <= 1'b0;
  end

  // a quad waits in A while a quad in B, X, C, S or D writes one of its pixels (B's mask as it came in). a_hz is the
  // register of that test for the next clock's A, B, X, C, S and D: A moves on (F comes in, A goes to B), waits (B
  // goes to X, X to C, C to S, S to D) or is empty (F comes in)
  logic hz_fa, hz_fb, hz_fx, hz_fc, hz_fs, hz_ab, hz_ax, hz_ac, hz_as;
  assign hz_fa = a_k == f_k && |(a_m & f_m);
  assign hz_fb = b_v && b_k == f_k && |(b_m & f_m);
  assign hz_fx = x_v && x_k == f_k && |(x_pm & f_m);
  assign hz_fc = c_v && c_k == f_k && |(c_pm & f_m);
  assign hz_fs = s_v && s_k == f_k && |(s_pm & f_m);
  assign hz_ab = b_v && b_k == a_k && |(b_m & a_m);
  assign hz_ax = x_v && x_k == a_k && |(x_pm & a_m);
  assign hz_ac = c_v && c_k == a_k && |(c_pm & a_m);
  assign hz_as = s_v && s_k == a_k && |(s_pm & a_m);
  assign a_adv = a_v && !a_hz;
  always_ff @(posedge clk)
    if (rst) a_hz <= 1'b0;
    else
      a_hz <= a_adv ? f_v && (hz_fa || hz_fb || hz_fx || hz_fc || hz_fs) : a_v ? hz_ab || hz_ax || hz_ac || hz_as
            : f_v && (hz_fb || hz_fx || hz_fc || hz_fs);

  logic [3:0][31:0] a_s;
  always_comb
    for (int k = 0; k < 4; k++) begin
      a_s[k] = a_c[k];
      for (int c = 0; c < 3; c++) a_s[k][8 * c +: 8] = a_c[k][8 * c +: 8] + a_fp[k][c][8:1] + 8'(a_fp[k][c][0]);
    end

  // ------------------------------------------------------------------------------------------------ the buffers
  logic [3:0][7:0]  pc_ra, pc_wa;
  logic [3:0][23:0] pc_rd, pc_wd;
  logic [3:0]       pc_we;
  logic [7:0][23:0] pz_rd, pz_wd;
  logic [7:0]       pz_we;
  logic             cl_c, cl_z;
  logic [7:0]       cl_a;
  logic [23:0]      cl_cv, cl_zv;

  // lane k at (2 r + (k >> 1 ^ qx & 1)) * 8 + (qx >> 1); its z bank 4 (k >> 1 ^ qx & 1) + 2 (qx & 1) + (k & 1) at
  // r * 8 + (qx >> 1)
  always_comb
    for (int k = 0; k < 4; k++) pc_ra[k] = {a_k[7:4], 1'(k >> 1) ^ a_k[0], a_k[3:1]};

  logic [6:0]           x_za;
  crl_pe4_buf u_buf (
    .clk(clk), .rb(rb),
    .pc_re(a_adv), .pc_ra(pc_ra), .pc_rd(pc_rd), .pc_we(pc_we), .pc_wa(pc_wa), .pc_wd(pc_wd),
    .pz_re(a_adv && a_pez), .pz_ra({a_k[7:4], a_k[3:1]}), .pz_rd(pz_rd), .pz_we(pz_we), .pz_wa(x_za),
    .pz_wd(pz_wd),
    .zb(zb), .zr_re(zr_re), .zr_a(zr_a), .zr_d(zr_d), .zw_m(zw_m), .zw_a(zw_a), .zw_d(zw_d),
    .tb_re(tb_re), .tb_we(tb_we), .tb_z(tb_z), .tb_a(tb_a), .tb_wd(tb_wd), .tb_rd(tb_rd),
    .cl_c(cl_c), .cl_z(cl_z), .cl_a(cl_a), .cl_cv(cl_cv), .cl_zv(cl_zv)
  );

  // ------------------------------------------------------------------------------------------------ B
  logic             b_pez, b_lp;
  logic [3:0][31:0] b_s;
  logic [3:0][23:0] b_z;
  st_t              b_st;
  logic [3:0]       d_we;
  logic [3:0][23:0] d_wd;
  logic [3:0]       b_zwe;

  always_ff @(posedge clk) begin
    if (a_adv) begin
      b_k   <= a_k;
      b_m   <= a_m;
      b_pez <= a_pez;
      b_lp  <= a_lp;
      b_s   <= a_s;
      b_z   <= a_z;
      b_st  <= a_st;
    end
    if (rst) b_v <= 1'b0;
    else b_v <= a_adv;
  end

  logic [3:0][23:0]     b_dw, b_dz;
  logic [3:0]           b_zp, b_pm;
  // z of lane k in bank zk (4.5), the quad's lanes in 4 of the 8 banks
  logic [7:0]       b_zbe;
  logic [7:0][23:0] b_zbd;
  always_comb begin
    b_zbe = '0;
    b_zbd = '0;
    for (int k = 0; k < 4; k++) begin
      logic [2:0] zk;
      zk       = {1'(k >> 1) ^ b_k[0], b_k[0], 1'(k & 1)};
      b_dw[k]  = pc_rd[k];
      b_dz[k]  = pz_rd[zk];
      b_zp[k]  = ztest(b_st.zf, b_z[k], b_dz[k]);
      b_zwe[k] = b_v && b_pez && b_m[k] && b_zp[k] && b_st.zu;
      b_pm[k]  = b_m[k] && (!b_pez || b_zp[k]);
      b_zbe[zk] = b_zwe[k];
      b_zbd[zk] = b_z[k];
    end
  end

  // ------------------------------------------------------------------------------------------------ X
  logic [3:0][31:0]     x_s, x_d;
  logic [3:0][23:0]     x_dw;
  st_t                  x_st;
  logic                 x_rt;
  logic [3:0][3:0][8:0] x_sfa, x_dfa;
  always_ff @(posedge clk) begin
    pz_we <= b_zbe;     // control, but only read with x_v: b_zbe has b_v in it
    pz_wd <= b_zbd;
    x_za  <= {b_k[7:4], b_k[3:1]};
    x_k   <= b_k;
    x_pm  <= b_pm;
    x_s   <= b_s;
    x_dw  <= b_dw;
    for (int k = 0; k < 4; k++) x_d[k] <= dec(b_st.fmt, b_dw[k]);
    x_st  <= b_st;
    if (rst) begin
      x_v   <= 1'b0;
      x_rt  <= 1'b0;
      pz_we <= '0;
    end else begin
      x_v   <= b_v;
      x_rt  <= b_v && b_lp;
    end
  end
  always_comb
    for (int k = 0; k < 4; k++)
      for (int c = 0; c < 4; c++) begin
        x_sfa[k][c] = bfac(x_st.sf, x_d[k][8 * c +: 8], x_s[k][31:24], x_d[k][31:24]);
        x_dfa[k][c] = bfac(x_st.df, x_s[k][8 * c +: 8], x_s[k][31:24], x_d[k][31:24]);
      end

  // ------------------------------------------------------------------------------------------------ C
  logic [3:0][31:0]     c_s, c_d;
  logic [3:0][3:0][8:0] c_sfa, c_dfa;
  logic [3:0][23:0]     c_dw;
  st_t                  c_st;
  always_ff @(posedge clk) begin
    c_k   <= x_k;
    c_pm  <= x_pm;
    c_s   <= x_s;
    c_d   <= x_d;
    c_sfa <= x_sfa;
    c_dfa <= x_dfa;
    c_dw  <= x_dw;
    c_st  <= x_st;
    if (rst) c_v <= 1'b0;
    else c_v <= x_v;
  end

  // blend: the products s sf, d df (a factor 256 has its other bits 0); the logic op (or s) bit by bit from its truth
  // table
  (* multstyle = "dsp" *) logic [3:0][3:0][15:0] c_pr1, c_pr2;
  logic [3:0][3:0][15:0] c_p1, c_p2;
  logic [3:0][3:0][7:0]  c_l;
  always_comb
    for (int k = 0; k < 4; k++)
      for (int c = 0; c < 4; c++) begin
        c_pr1[k][c] = 16'(c_s[k][8 * c +: 8] * c_sfa[k][c][7:0]);
        c_pr2[k][c] = 16'(c_d[k][8 * c +: 8] * c_dfa[k][c][7:0]);
        c_p1[k][c] = c_pr1[k][c] | (c_sfa[k][c][8] ? 16'(c_s[k][8 * c +: 8]) << 8 : 16'd0);
        c_p2[k][c] = c_pr2[k][c] | (c_dfa[k][c][8] ? 16'(c_d[k][8 * c +: 8]) << 8 : 16'd0);
        for (int j = 0; j < 8; j++) c_l[k][c][j] = c_st.lt[{c_s[k][8 * c + j], c_d[k][8 * c + j]}];
      end

  // ------------------------------------------------------------------------------------------------ S
  logic [3:0][3:0][15:0] s_p1, s_p2;
  logic [3:0][3:0][7:0]  s_l;
  logic [3:0][23:0]      s_dw;
  st_t                   s_st;
  always_ff @(posedge clk) begin
    s_k   <= c_k;
    s_pm  <= c_pm;
    s_p1  <= c_p1;
    s_p2  <= c_p2;
    s_l   <= c_l;
    s_dw  <= c_dw;
    s_st  <= c_st;
    if (rst) s_v <= 1'b0;
    else s_v <= c_v;
  end

  // the sum (17 bits: the model's) >> 8, saturated; or the logic op; dst alpha
  logic [3:0][31:0] s_o;
  always_comb
    for (int k = 0; k < 4; k++) begin
      for (int c = 0; c < 4; c++) begin
        logic [16:0] acc;
        acc = 17'(s_p1[k][c]) + 17'(s_p2[k][c]);
        s_o[k][8 * c +: 8] = !s_st.bl ? s_l[k][c] : acc[16] ? 8'hFF : acc[15:8];
      end
      if (s_st.da) s_o[k][31:24] = s_st.dav;
    end

  // ------------------------------------------------------------------------------------------------ D
  logic [3:0][31:0]     d_o;
  logic [3:0][23:0]     d_dw;
  st_t                  d_st;
  logic                 d_f2;
  always_ff @(posedge clk) begin
    d_k   <= s_k;
    d_pm  <= s_pm;
    d_o   <= s_o;
    d_dw  <= s_dw;
    d_st  <= s_st;
    d_f2  <= s_st.fmt == 3'd2;
    if (rst) d_v <= 1'b0;
    else d_v <= s_v;
  end

  // dither (RGBA6 / RGB565): v + (bayer << (k - 2)) - (v >> (8 - k)), k the bits dropped, bayer {0, 2, 3, 1} by
  // (y & 1) * 2 + (x & 1) of the lane's pixel; encode; WMASK
  localparam logic [3:0][1:0] BAYER = {2'd1, 2'd3, 2'd2, 2'd0};
  always_comb
    for (int k = 0; k < 4; k++) begin
      logic [3:0][7:0] o;
      logic [2:0][7:0] t;
      logic [1:0]      dv;
      logic [23:0]     nv;
      dv = BAYER[2'(k) ^ {d_k[0], 1'b0}];
      o  = d_o[k];
      for (int c = 0; c < 3; c++) begin
        // one add: v + e, e = (bayer << (k - 2)) - (v >> (8 - k)), -7 .. 6
        logic [3:0] e;
        e = '0;
        if (d_st.di) begin
          if (d_f2 && c != 1) e = {1'b0, dv, 1'b0} - {1'b0, o[c][7:5]};
          else e = {2'b0, dv} - {2'b0, o[c][7:6]};
        end
        t[c] = o[c] + {{4{e[3]}}, e};
      end
      nv = enc(d_st.fmt, {o[3], t[2], t[1], t[0]});
      d_wd[k]  = (d_dw[k] & ~d_st.wm) | (nv & d_st.wm);
      d_we[k]  = d_v && d_pm[k];
      pc_we[k] = d_we[k];
      pc_wd[k] = d_wd[k];
      pc_wa[k] = {d_k[7:4], 1'(k >> 1) ^ d_k[0], d_k[3:1]};
    end

  // ------------------------------------------------------------------------------------------------ tiles
  // mt: no quad in A .. D , from a register: the stages of the clock before it (none in F .. S then , none in A .. D now)
  logic       clr, cw0, cw1, zw0, zw1, empty, mt, begn, zdirty;
  logic [7:0] ccnt;
  assign empty  = !f_v && mt;
  assign tc_rdy = !clr && (!tc_swap || (held && empty));
  assign begn   = tc_v && !tc_swap && !clr;  // BEGIN taken: a path of its own , without the SWAP's empty
  assign busy   = clr;
  assign idle   = empty && !clr;
  assign cl_a   = ccnt;
  assign zdirty = |pz_we;
  assign tb_cw  = rb ? cw0 : cw1;
  assign tb_zw  = rb ? zw0 : zw1;

  always_ff @(posedge clk) begin
    mt <= rst || !(f_v || a_v || b_v || x_v || c_v || s_v);
    if (rst) begin
      rb     <= 1'b0;
      held   <= 1'b1;
      clr    <= 1'b0;
      cl_c   <= 1'b0;
      cl_z   <= 1'b0;
      ccnt   <= '0;
      cw0    <= 1'b0;
      cw1    <= 1'b0;
      zw0    <= 1'b0;
      zw1    <= 1'b0;
      pez_rn <= '0;
    end else begin
      if (take && in_eot) held <= 1'b1;
      // a PEZ prim retires as its lp quad's z is written (the end of X)
      if (x_rt) pez_rn <= pez_rn + 1'b1;
      if (clr) begin
        ccnt <= ccnt + 1'b1;
        if (ccnt == 8'hFF) begin
          clr  <= 1'b0;
          cl_c <= 1'b0;
          cl_z <= 1'b0;
        end
      end
      if (tc_v && tc_rdy && tc_swap) begin
        rb   <= !rb;
        held <= 1'b0;
      end
      if (begn) begin
        if (rb) begin
          cw0 <= 1'b0;
          zw0 <= 1'b0;
        end else begin
          cw1 <= 1'b0;
          zw1 <= 1'b0;
        end
        cl_c  <= tc_cc;
        cl_z  <= tc_zc;
        clr   <= tc_cc || tc_zc;
        ccnt  <= '0;
        cl_cv <= tc_cv;
        cl_zv <= tc_zv;
      end
      // dirty bits, after BEGIN's (a write in its clock stays dirty): the pe's writes go to the render buffer (no
      // SWAP while a quad is in flight), the z port's to buffer zb
      if (|d_we) begin
        if (rb) cw1 <= 1'b1;
        else cw0 <= 1'b1;
      end
      if ((zdirty && !rb) || (|zw_m && !zb)) zw0 <= 1'b1;
      if ((zdirty && rb) || (|zw_m && zb)) zw1 <= 1'b1;
    end
  end

`ifndef SYNTHESIS
  // the protocol (RTL.md 4.5, 4.9): what the buffer muxes would silently drop
  logic zp;
  assign zp = zr_re || |zw_m;
  always_ff @(posedge clk)
    if (!rst) begin
      if (mt != !(a_v || b_v || x_v || c_v || s_v || d_v)) $error("crl_pe4: the empty register");
      for (int k = 0; k < 4; k++)
        if (x_v && x_d[k] != dec(x_st.fmt, x_dw[k])) $error("crl_pe4: the decoded word");
      if (zp && zb == rb && ((f_v && f_pez) || (a_v && a_pez) || (b_v && b_pez) || (x_v && |pz_we)))
        $error("crl_pe4: z port on the render buffer with a PEZ quad in flight (the late-z drain)");
      if (zp && zb != rb && clr && cl_z) $error("crl_pe4: z port on the other buffer during its z clear");
      if (zp && zb != rb && (tb_re || tb_we) && tb_z) $error("crl_pe4: z port and tb z in one clock");
      if (clr && (tb_we || tb_re)) $error("crl_pe4: tb during a clear");
      if (tc_v && tc_rdy && !tc_swap && (zp && zb != rb || tb_we))
        $error("crl_pe4: the other buffer used in the clock of BEGIN (before its load: not isp_hsr's yet)");
    end
`endif
endmodule
