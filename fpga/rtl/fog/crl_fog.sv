// crl_fog: the fog factor of a quad (docs/fpga/RTL.md 6.10, 4.17), between the TEV and the PE. Bit exact with
// mdl_fog_factor (fpga/model/mdl_fog.cpp) for the state of gx_fog_setup, ofs_x = (SCISSOR_OFS & 0x3FF) * 2, x = 32 tx +
// 2 qx (tx: tile bits 0-4) and z the TEV's zf (the z texture's z, else gx_fog_z); type 0 gives 0.
//
// In: the TEV's output (its o_*, here i_*); the state port (4.2): BP 0x59 SCISSOR_OFS, 0xE8 FOG_RANGE, 0xE9-0xED
// RANGE_K, 0xEE-0xF1 FOG0-3 per state slot, a word applying to the quads taken after it (the cp reloads a slot no quad
// in here uses). Out: the PE input (4.8) with in_f (0 .. 256); tile and zf end here, the rest passes unchanged.
//
// How: the quad's other fields (247 bits) go into a FIFO of 2^QLG words as it is taken (MLAB, in 10 bit slices: a
// slice is under yosys' M10K floor); its tile x, qx and zf go down a free running pipe of LAT = 20 clocks (s0 - s17,
// s4r and s10a, a product a stage), whose factor goes into a second FIFO (9 bits) in order. The output register takes
// the head word once its factor is in. i_rdy is a flop: the FIFO holds every quad in the pipe, so the input waits only on the output.
//   s0  the quad as taken: x, zf, slot
//   s1  z >> bsh; ofs_x - center
//   s2  den = b - (z >> bsh) (24 bits, wraps), or z (ortho); d = (x | 1) + ofs_x - center
//   s3  n = bits(den); |d| held at 320
//   s4r dm = den's top 12 bits (the reciprocal's address to the M10K); the exponent's terms; k[i], k[i + 1]
//   s4  the M10K's output register; the exponent; k[i + 1] - k[i]
//   s5  R = rcp12(dm) (the table's base less its slope times dm & 7: two picks of s, 2s, 3s, 4s), or dm (ortho), or
//       2^12 (den 0) as the same sum; (k[i + 1] - k[i]) t (13 x 5)
//   s6  a R (12 x 13); k
//   s7  m, e of a R (e held at 255, ortho m 0 at e <= 0); k's top 12 bits
//   s8  m k (12 x 12); e - 12 (k 0) or e + bits(k) - 9
//   s9  m, e of m k; e held at >= 0, e 0 w/ m 2048 is 0
//   s10 fsub: which is larger, the exponent difference
//   s10a the smaller aligned (2 guard bits, a sticky)
//   s11 the 16-bit sum
//   s12 the round, the 0 / 2047 cases
//   s13 r: the sum at 2^(he - 130), held at 2047
//   s14 r or 2047 - r (backexp); r + (r >> 10)
//   s15 the square (exp2, 11 x 12)
//   s16 E: the 256 x 7 exp table (logic), the shift
//   s17 the curve's F, F + (F >> 7) into the FIFO
// Products in logic, no DSP. Latency LAT + 1 clocks from a quad taken to in_v (21); a quad a clock under any stall
// pattern.
(* multstyle = "logic" *)
module crl_fog #(
  parameter int TYW = 5,   // tile y bits (RTL.md 4.6: i_tile is 5 + TYW bits)
  parameter int QLG = 5    // the FIFO: 2^QLG quads (at least LAT + 4 for a quad a clock)
) (
  input  logic           clk,
  input  logic           rst,
  // state port
  input  logic           bp_v,
  input  logic [1:0]     bp_slot,
  input  logic [31:0]    bp_d,
  // from the tev
  input  logic           i_v,
  output logic           i_rdy,
  input  logic [5:0]     i_prim,
  input  logic [1:0]     i_slot,
  input  logic [3:0]     i_qx,
  input  logic [3:0]     i_r,
  input  logic [4+TYW:0] i_tile,
  input  logic [3:0]     i_mask,
  input  logic           i_pez,
  input  logic           i_eot,
  input  logic           i_lp,
  input  logic [127:0]   i_c,
  input  logic [95:0]    i_z,
  input  logic [23:0]    i_zf,
  // to the pe
  output logic           in_v,
  input  logic           in_rdy,
  output logic [5:0]     in_prim,
  output logic [1:0]     in_slot,
  output logic [3:0]     in_qx,
  output logic [3:0]     in_r,
  output logic [3:0]     in_m,
  output logic [127:0]   in_c,
  output logic [95:0]    in_z,
  output logic [8:0]     in_f,
  output logic           in_pez,
  output logic           in_lp,
  output logic           in_eot,
  output logic           idle
);
  localparam int D = 1 << QLG, LAT = 20;
  // 2^-x (x 8 fraction bits) w/o its bit 7 (set but for the last entry): gx_fog_exp
  localparam logic [255:0][6:0] EXP = {
    7'h7F, 7'h00, 7'h01, 7'h01, 7'h01, 7'h02, 7'h02, 7'h02, 7'h03, 7'h03, 7'h03, 7'h04, 7'h04, 7'h04, 7'h05, 7'h05,
    7'h06, 7'h06, 7'h06, 7'h07, 7'h07, 7'h07, 7'h08, 7'h08, 7'h08, 7'h09, 7'h09, 7'h0A, 7'h0A, 7'h0A, 7'h0B, 7'h0B,
    7'h0B, 7'h0C, 7'h0C, 7'h0D, 7'h0D, 7'h0D, 7'h0E, 7'h0E, 7'h0E, 7'h0F, 7'h0F, 7'h10, 7'h10, 7'h10, 7'h11, 7'h11,
    7'h12, 7'h12, 7'h12, 7'h13, 7'h13, 7'h14, 7'h14, 7'h14, 7'h15, 7'h15, 7'h16, 7'h16, 7'h16, 7'h17, 7'h17, 7'h18,
    7'h18, 7'h18, 7'h19, 7'h19, 7'h1A, 7'h1A, 7'h1B, 7'h1B, 7'h1B, 7'h1C, 7'h1C, 7'h1D, 7'h1D, 7'h1D, 7'h1E, 7'h1E,
    7'h1F, 7'h1F, 7'h20, 7'h20, 7'h20, 7'h21, 7'h21, 7'h22, 7'h22, 7'h23, 7'h23, 7'h24, 7'h24, 7'h24, 7'h25, 7'h25,
    7'h26, 7'h26, 7'h27, 7'h27, 7'h28, 7'h28, 7'h29, 7'h29, 7'h29, 7'h2A, 7'h2A, 7'h2B, 7'h2B, 7'h2C, 7'h2C, 7'h2D,
    7'h2D, 7'h2E, 7'h2E, 7'h2F, 7'h2F, 7'h2F, 7'h30, 7'h30, 7'h31, 7'h31, 7'h32, 7'h32, 7'h33, 7'h33, 7'h34, 7'h34,
    7'h35, 7'h35, 7'h36, 7'h36, 7'h37, 7'h37, 7'h38, 7'h38, 7'h39, 7'h39, 7'h3A, 7'h3A, 7'h3B, 7'h3B, 7'h3C, 7'h3C,
    7'h3D, 7'h3D, 7'h3E, 7'h3E, 7'h3F, 7'h3F, 7'h40, 7'h40, 7'h41, 7'h41, 7'h42, 7'h43, 7'h43, 7'h44, 7'h44, 7'h45,
    7'h45, 7'h46, 7'h46, 7'h47, 7'h47, 7'h48, 7'h48, 7'h49, 7'h49, 7'h4A, 7'h4B, 7'h4B, 7'h4C, 7'h4C, 7'h4D, 7'h4D,
    7'h4E, 7'h4E, 7'h4F, 7'h50, 7'h50, 7'h51, 7'h51, 7'h52, 7'h52, 7'h53, 7'h54, 7'h54, 7'h55, 7'h55, 7'h56, 7'h56,
    7'h57, 7'h58, 7'h58, 7'h59, 7'h59, 7'h5A, 7'h5B, 7'h5B, 7'h5C, 7'h5C, 7'h5D, 7'h5E, 7'h5E, 7'h5F, 7'h5F, 7'h60,
    7'h61, 7'h61, 7'h62, 7'h62, 7'h63, 7'h64, 7'h64, 7'h65, 7'h65, 7'h66, 7'h67, 7'h67, 7'h68, 7'h69, 7'h69, 7'h6A,
    7'h6A, 7'h6B, 7'h6C, 7'h6C, 7'h6D, 7'h6E, 7'h6E, 7'h6F, 7'h70, 7'h70, 7'h71, 7'h72, 7'h72, 7'h73, 7'h74, 7'h74,
    7'h75, 7'h76, 7'h76, 7'h77, 7'h78, 7'h78, 7'h79, 7'h7A, 7'h7A, 7'h7B, 7'h7C, 7'h7C, 7'h7D, 7'h7E, 7'h7E, 7'h7F
  };

  // ------------------------------------------------------------------------------------------------ state port
  logic        bv;
  logic [1:0]  bs;
  logic [7:0]  ba;
  logic [23:0] bd;
  always_ff @(posedge clk) begin
    bv <= rst ? 1'b0 : bp_v;
    bs <= bp_slot;
    ba <= bp_d[31:24];
    bd <= bp_d[23:0];
  end
  // per slot, in MLAB (a LAB a memory and read address, 20 bits): SCISSOR_OFS, FOG_RANGE (range, center), b's low 20
  // bits, a (sign, e, m), c (sign, e, m); RANGE_K's low and high halves at {slot, register}. In flops: b's high 4 bits,
  // bsh, ortho and type
  logic [9:0]      m_ofs [4];
  logic [10:0]     m_rg [4];
  logic [19:0]     m_b [4];
  logic [3:0][3:0] r_bh;
  logic [19:0]     m_a [4], m_c [4];
  // the range table: async reads, MLABs (Quartus: registers w/o the ramstyle)
  (* ramstyle = "MLAB, no_rw_check" *) logic [11:0] m_klo [32];
  (* ramstyle = "MLAB, no_rw_check" *) logic [11:0] m_khi [32];
  logic [3:0][4:0] r_sh;
  logic [3:0][3:0] r_ty;
  always_ff @(posedge clk) begin
    if (bv && ba == 8'h59) m_ofs[bs] <= bd[9:0];
    if (bv && ba == 8'hE8) m_rg[bs] <= bd[10:0];
    if (bv && ba == 8'hEE) m_a[bs] <= bd[19:0];
    if (bv && ba == 8'hEF) begin
      m_b[bs]  <= bd[19:0];
      r_bh[bs] <= bd[23:20];
    end
    if (bv && ba == 8'hF0) r_sh[bs] <= bd[4:0];
    if (bv && ba == 8'hF1) begin
      m_c[bs]  <= bd[19:0];
      r_ty[bs] <= bd[23:20];
    end
    if (bv && ba >= 8'hE9 && ba <= 8'hED) begin
      m_klo[{bs, 3'(ba - 8'hE9)}] <= bd[11:0];
      m_khi[{bs, 3'(ba - 8'hE9)}] <= bd[23:12];
    end
  end

  // ------------------------------------------------------------------------------------------------ the fifo
  // nq: quads taken and not out (i_rdy while under D - 1), nf: factors in and not out (the head ready)
  logic [249:0] pw, pr;
  logic [8:0]   fq [D];
  logic [QLG-1:0] wp, rp, dp;
  logic [QLG:0] nq, nf;
  logic         acc, pop, fv;
  logic [8:0]   f17;
  assign acc  = i_v && i_rdy;
  assign pop  = nf != '0 && (!in_v || in_rdy);
  assign idle = !in_v && nq == '0;
  assign pw   = {3'd0, i_prim, i_slot, i_qx, i_r, i_mask, i_pez, i_eot, i_lp, i_c, i_z};
  genvar gv_k;
  generate
  for (gv_k = 0; gv_k < 25; gv_k++) begin : g_pq
    logic [9:0] pq [D];
    always_ff @(posedge clk) if (acc) pq[wp] <= pw[10*gv_k +: 10];
    assign pr[10*gv_k +: 10] = pq[rp];
  end
  endgenerate
  always_ff @(posedge clk) begin
    if (fv) fq[dp] <= f17;
    if (pop) begin
      {in_prim, in_slot, in_qx, in_r, in_m, in_pez, in_eot, in_lp, in_c, in_z} <= pr[246:0];
      in_f <= fq[rp];
    end
    if (rst) begin
      wp    <= '0;
      rp    <= '0;
      dp    <= '0;
      nq    <= '0;
      nf    <= '0;
      in_v  <= 1'b0;
      i_rdy <= 1'b0;
    end else begin
      wp    <= wp + QLG'(acc);
      rp    <= rp + QLG'(pop);
      dp    <= dp + QLG'(fv);
      nq    <= nq + (QLG+1)'(acc) - (QLG+1)'(pop);
      nf    <= nf + (QLG+1)'(fv) - (QLG+1)'(pop);
      if (!in_v || in_rdy) in_v <= nf != '0;
      i_rdy <= nq + (QLG+1)'(acc) - (QLG+1)'(pop) <= (QLG+1)'(D - 2);
    end
  end

  // ------------------------------------------------------------------------------------------------ the pipe
  // s0 - s16's valids ; s17's factor is written into the FIFO
  logic [LAT-2:0] sv;
  always_ff @(posedge clk) sv <= rst ? '0 : {sv[LAT-3:0], acc};
  assign fv = sv[LAT-2];
  // the bits of v (0: none) : the top one by a prefix or
  function automatic logic [4:0] nbits24(input logic [23:0] v);
    logic [23:0] h;
    h = 24'd0;
    for (int i = 0; i < 24; i++) h[i] = v[i] && (v >> (i + 1)) == 24'd0;
    nbits24 = 5'd0;
    for (int i = 0; i < 24; i++) nbits24 |= h[i] ? 5'(i + 1) : 5'd0;
  endfunction
  function automatic logic [3:0] nbits12(input logic [11:0] v);
    logic [11:0] h;
    h = 12'd0;
    for (int i = 0; i < 12; i++) h[i] = v[i] && (v >> (i + 1)) == 12'd0;
    nbits12 = 4'd0;
    for (int i = 0; i < 12; i++) nbits12 |= h[i] ? 4'(i + 1) : 4'd0;
  endfunction

  // s0: the quad as taken
  logic [1:0]  s0_sl;
  logic [8:0]  s0_x;    // x >> 1: tx, qx
  logic [23:0] s0_z;
  always_ff @(posedge clk) begin
    s0_sl <= i_slot;
    s0_x  <= {i_tile[4:0], i_qx};
    s0_z  <= i_zf;
  end

  // s1: z >> bsh ; ofs_x - center
  logic [1:0]  s1_sl;
  logic [23:0] s1_z, s1_zs;
  logic [11:0] s1_oc;
  logic [8:0]  s1_x;
  logic        s1_or, s1_rg;
  logic [2:0]  s1_ty;
  always_ff @(posedge clk) begin
    s1_sl <= s0_sl;
    s1_rg <= m_rg[s0_sl][10];
    s1_z  <= s0_z;
    s1_x  <= s0_x;
    s1_or <= r_ty[s0_sl][0];
    s1_ty <= r_ty[s0_sl][3:1];
    s1_zs <= s0_z >> r_sh[s0_sl];
    s1_oc <= {1'b0, m_ofs[s0_sl], 1'b0} - {2'd0, m_rg[s0_sl][9:0]};
  end

  // s2: den = b - (z >> bsh) (24 bits, wraps), or z (ortho) ; d = (x | 1) + ofs_x - center
  logic [1:0]  s2_sl;
  logic [23:0] s2_val;
  logic [12:0] s2_dx;
  logic        s2_or, s2_rg;
  logic [2:0]  s2_ty;
  always_ff @(posedge clk) begin
    s2_sl  <= s1_sl;
    s2_or  <= s1_or;
    s2_rg  <= s1_rg;
    s2_ty  <= s1_ty;
    s2_val <= s1_or ? s1_z : {r_bh[s1_sl], m_b[s1_sl]} - s1_zs;
    s2_dx  <= {3'd0, s1_x, 1'b1} + {s1_oc[11], s1_oc};
  end

  // s3: the bits of den ; |d| held at 320
  logic [11:0] ad3;
  assign ad3 = s2_dx[12] ? 12'(-s2_dx) : s2_dx[11:0];
  logic [1:0]  s3_sl;
  logic [23:0] s3_val;
  logic [4:0]  s3_n;
  logic [8:0]  s3_d;
  logic        s3_or, s3_rg;
  logic [2:0]  s3_ty;
  always_ff @(posedge clk) begin
    s3_sl  <= s2_sl;
    s3_or  <= s2_or;
    s3_rg  <= s2_rg;
    s3_ty  <= s2_ty;
    s3_val <= s2_val;
    s3_n   <= nbits24(s2_val);
    s3_d   <= ad3 > 12'd320 ? 9'd320 : ad3[8:0];
  end

  // s4r: the top 12 bits (the reciprocal's address); the exponent: ortho ae + n - 25, den 0 ae + 127 (as 2^12: the
  // product's carry adds the 1), else ae + 24 - n ; the k pair: k[0] = 256, k[2j + 1] the low half of RANGE_K j,
  // k[2j + 2] its high half (k[i + 1] at i 10 is any: t is 0 there)
  logic [23:0] nv4;
  logic [7:0]  ae4;
  logic [9:0]  ea4;
  logic [3:0]  i4;
  logic [11:0] lo4, hi4, k04, k14;
  assign nv4 = s3_val << (5'd24 - s3_n);
  assign ae4 = m_a[s3_sl][18:11];
  assign ea4 = s3_or ? {5'd0, s3_n} - 10'd25 : s3_n == 5'd0 ? 10'd126 : 10'd24 - {5'd0, s3_n};
  assign i4  = s3_d[8:5];
  assign lo4 = m_klo[{s3_sl, i4[3:1]}];
  assign hi4 = m_khi[{s3_sl, i4[3:1] - 3'(!i4[0])}];
  assign k04 = i4 == 4'd0 ? 12'd256 : i4[0] ? lo4 : hi4;
  assign k14 = i4[0] ? hi4 : lo4;
  logic [1:0]  s4r_sl;
  logic [11:0] s4r_dm, s4r_am, s4r_k0, s4r_k1;
  logic [4:0]  s4r_t;
  logic [7:0]  s4r_ae;
  logic [9:0]  s4r_ea;
  logic        s4r_n0, s4r_as, s4r_or, s4r_rg;
  logic [2:0]  s4r_ty;
  logic [35:0] rom_q;
  crl_fog_rcp u_rcp (.clk(clk), .ra(nv4[22:15]), .rd(rom_q));
  always_ff @(posedge clk) begin
    s4r_sl <= s3_sl;
    s4r_or <= s3_or;
    s4r_rg <= s3_rg;
    s4r_ty <= s3_ty;
    s4r_dm <= nv4[23:12];
    s4r_n0 <= s3_n == 5'd0;
    s4r_am <= ae4 != 8'd0 ? {1'b1, m_a[s3_sl][10:0]} : 12'd0;
    s4r_as <= m_a[s3_sl][19];
    s4r_ae <= ae4;
    s4r_ea <= ea4;
    s4r_k0 <= k04;
    s4r_k1 <= k14;
    s4r_t  <= s3_d[4:0];
  end

  // s4: the table's output register ; the exponent ; k[i + 1] - k[i]
  logic [1:0]  s4_sl;
  logic [11:0] s4_dm, s4_am, s4_k0;
  logic [12:0] s4_kd;
  logic [4:0]  s4_t;
  logic [9:0]  s4_e0;
  logic        s4_n0, s4_as, s4_or, s4_rg;
  logic [2:0]  s4_ty;
  always_ff @(posedge clk) begin
    s4_sl <= s4r_sl;
    s4_or <= s4r_or;
    s4_rg <= s4r_rg;
    s4_ty <= s4r_ty;
    s4_dm <= s4r_dm;
    s4_n0 <= s4r_n0;
    s4_am <= s4r_am;
    s4_as <= s4r_as;
    s4_e0 <= {2'd0, s4r_ae} + s4r_ea;
    s4_k0 <= s4r_k0;
    s4_kd <= {1'b0, s4r_k1} - {1'b0, s4r_k0};
    s4_t  <= s4r_t;
  end

  // s5: R = rcp12(dm) = (8 rom(i) - slope f) >> 7 , slope f = {0, s, 2s, 3s}[f & 3] + (f & 4 ? 4s : 0) ; ortho dm , den 0
  // 2^12 as the same sum w/ rom(i) dm << 4 or 2^16 and no slope ; (k[i + 1] - k[i]) t
  logic [16:0] rb5;
  logic [11:0] ra5, rc5;
  logic        rz5;
  assign rz5 = s4_or || s4_n0;
  assign rb5 = s4_or ? {1'b0, s4_dm, 4'd0} : s4_n0 ? 17'h10000 : {~rom_q[24], rom_q[24:9]};
  assign ra5 = rz5 ? 12'd0 : s4_dm[1:0] == 2'd1 ? {3'd0, rom_q[8:0]} : s4_dm[1:0] == 2'd2 ? {2'd0, rom_q[8:0], 1'b0}
                                                                     : s4_dm[1:0] == 2'd3 ? {1'b0, rom_q[35:25]} : 12'd0;
  assign rc5 = rz5 || !s4_dm[2] ? 12'd0 : {1'b0, rom_q[8:0], 2'd0};
  logic [1:0]  s5_sl;
  logic [12:0] s5_x;
  logic [11:0] s5_am, s5_k0;
  logic [17:0] s5_kp;
  logic [9:0]  s5_e0;
  logic        s5_as, s5_or, s5_rg;
  logic [2:0]  s5_ty;
  always_ff @(posedge clk) begin
    s5_sl <= s4_sl;
    s5_or <= s4_or;
    s5_rg <= s4_rg;
    s5_ty <= s4_ty;
    s5_am <= s4_am;
    s5_as <= s4_as;
    s5_e0 <= s4_e0;
    s5_x  <= 13'(({rb5, 3'd0} - {8'd0, ra5} - {8'd0, rc5}) >> 7);
    s5_k0 <= s4_k0;
    s5_kp <= 18'($signed({{5{s4_kd[12]}}, s4_kd}) * $signed({13'd0, s4_t}));
  end

  // s6: a R ; k = k[i] + ((k[i + 1] - k[i]) t + 16 >> 5)
  logic [17:0] kk6;
  assign kk6 = s5_kp + 18'd16;
  logic [1:0]  s6_sl;
  logic [23:0] s6_p;
  logic [9:0]  s6_e0;
  logic [11:0] s6_k;
  logic        s6_as, s6_or, s6_rg;
  logic [2:0]  s6_ty;
  always_ff @(posedge clk) begin
    s6_sl <= s5_sl;
    s6_or <= s5_or;
    s6_rg <= s5_rg;
    s6_ty <= s5_ty;
    s6_as <= s5_as;
    s6_e0 <= s5_e0;
    s6_p  <= 24'(s5_am * s5_x);
    s6_k  <= s5_k0 + kk6[16:5];
  end

  // s7: m, e of a R (e held at 255, ortho m 0 at e <= 0) ; k's top 12 bits
  logic [9:0]  e7;
  logic [3:0]  kn7;
  assign e7  = s6_e0 + 10'(s6_p[23]);
  assign kn7 = nbits12(s6_k);
  logic [1:0]  s7_sl;
  logic [11:0] s7_m, s7_km;
  logic [9:0]  s7_e;
  logic [3:0]  s7_kn;
  logic        s7_as, s7_rg, s7_kz;
  logic [2:0]  s7_ty;
  always_ff @(posedge clk) begin
    s7_sl <= s6_sl;
    s7_ty <= s6_ty;
    s7_as <= s6_as;
    s7_rg <= s6_rg;
    s7_m  <= s6_or && ($signed(e7) <= 0) ? 12'd0 : s6_p[23] ? s6_p[23:12] : s6_p[22:11];
    s7_e  <= $signed(e7) > 255 ? 10'd255 : e7;
    s7_km <= s6_k << (4'd12 - kn7);
    s7_kn <= kn7;
    s7_kz <= s6_k == 12'd0;
  end

  // s8: m k ; e - 12 (k 0 acts as 1/4096) or e + kn - 9 , w/o the product's carry
  logic [1:0]  s8_sl;
  logic [23:0] s8_p;
  logic [11:0] s8_m;
  logic [9:0]  s8_e;
  logic        s8_rk, s8_as;
  logic [2:0]  s8_ty;
  always_ff @(posedge clk) begin
    s8_sl <= s7_sl;
    s8_ty <= s7_ty;
    s8_as <= s7_as;
    s8_m  <= s7_m;
    s8_p  <= s7_m * s7_km;
    s8_rk <= s7_rg && !s7_kz;
    s8_e  <= !s7_rg ? s7_e : s7_kz ? s7_e - 10'd12 : s7_e + {6'd0, s7_kn} - 10'd9;
  end

  // s9: m, e into the sum: e held at >= 0, e 0 w/ a 0 fraction is 0
  logic [9:0]  e9a, e9;
  logic [11:0] m9;
  assign e9a = s8_e + 10'(s8_p[23]);
  assign e9  = !s8_rk ? s8_e : $signed(e9a) > 255 ? 10'd255 : e9a;
  assign m9  = !s8_rk ? s8_m : s8_p[23] ? s8_p[23:12] : s8_p[22:11];
  logic [1:0]  s9_sl;
  logic [11:0] s9_m;
  logic [7:0]  s9_e;
  logic        s9_as;
  logic [2:0]  s9_ty;
  always_ff @(posedge clk) begin
    s9_sl <= s8_sl;
    s9_ty <= s8_ty;
    s9_as <= s8_as;
    s9_e  <= e9[9] ? 8'd0 : e9[7:0];
    s9_m  <= (e9[9] || e9 == 10'd0) && m9 == 12'd2048 ? 12'd0 : m9;
  end

  // s10: fsub (ze - c): the larger first, the exponent difference (used w/ a smaller that is not 0: then >= 0)
  logic [7:0]  ce10, d10;
  logic [11:0] cm10;
  logic        cs10, sw10;
  assign ce10 = m_c[s9_sl][18:11];
  assign cm10 = m_c[s9_sl][18:0] != 19'd0 ? {1'b1, m_c[s9_sl][10:0]} : 12'd0;
  assign cs10 = !m_c[s9_sl][19];
  assign sw10 = s9_m == 12'd0 || (cm10 != 12'd0 && (ce10 > s9_e || (ce10 == s9_e && cm10 > s9_m)));
  assign d10  = sw10 ? ce10 - s9_e : s9_e - ce10;
  logic [11:0] s10_hm, s10_lm;
  logic [7:0]  s10_he;
  logic [3:0]  s10_d;
  logic        s10_hs, s10_ls, s10_dg;
  logic [2:0]  s10_ty;
  always_ff @(posedge clk) begin
    s10_ty <= s9_ty;
    s10_hm <= sw10 ? cm10 : s9_m;
    s10_lm <= sw10 ? s9_m : cm10;
    s10_hs <= sw10 ? cs10 : s9_as;
    s10_ls <= sw10 ? s9_as : cs10;
    s10_he <= sw10 ? ce10 : s9_e;
    s10_d  <= d10[3:0];
    s10_dg <= d10[7:4] != 4'd0;
  end

  // s10a: the smaller w/ 3 low bits (the last sticky: its bits under 2^(d - 3)) at the larger's exponent (past 15 only
  // the sticky)
  logic [14:0] al11, y11;
  logic [11:0] lk11;
  logic        st11;
  assign al11 = {s10_lm, 3'd0} >> s10_d;
  always_comb for (int j = 0; j < 12; j++) lk11[j] = 5'(j) + 5'd3 < {1'b0, s10_d};
  assign st11 = s10_dg ? s10_lm != 12'd0 : (s10_lm & lk11) != 12'd0;
  assign y11  = (s10_dg ? 15'd0 : al11) | 15'(st11);
  logic [14:0] s10a_y;
  logic [11:0] s10a_hm;
  logic [7:0]  s10a_he;
  logic        s10a_hs, s10a_ls, s10a_ln;
  logic [2:0]  s10a_ty;
  always_ff @(posedge clk) begin
    s10a_ty <= s10_ty;
    s10a_y  <= y11;
    s10a_hm <= s10_hm;
    s10a_he <= s10_he;
    s10a_hs <= s10_hs;
    s10a_ls <= s10_ls;
    s10a_ln <= s10_lm != 12'd0;
  end

  // s11: the 16-bit sum ; he's cases
  logic [15:0] s11_s;
  logic [7:0]  s11_he;
  logic [4:0]  s11_sh;
  logic        s11_hz, s11_hs, s11_ls, s11_ln, s11_hf, s11_lo, s11_hi;
  logic [2:0]  s11_ty;
  always_ff @(posedge clk) begin
    s11_ty <= s10a_ty;
    s11_he <= s10a_he;
    s11_hs <= s10a_hs;
    s11_ls <= s10a_ls;
    s11_hz <= s10a_hm == 12'd0;
    s11_ln <= s10a_ln;
    s11_hf <= s10a_he == 8'hFF;
    s11_lo <= s10a_he < 8'd114;
    s11_hi <= s10a_he > 8'd141;
    s11_sh <= 5'(8'd141 - s10a_he);
    s11_s  <= s10a_ls ? {1'b0, s10a_hm, 3'd0} - {1'b0, s10a_y} : {1'b0, s10a_hm, 3'd0} + {1'b0, s10a_y};
  end

  // s12: rounded up only on a carry w/ all 3 low bits set. 0: no larger, a carry out of 255, a 0 sum, negative, he
  // under 114. 2047: a difference of the same signs whose exponent drops below 0 (he + bits(s) < 15), he over 141
  logic        cy12, z12, w12;
  assign cy12 = s11_s[15];
  assign z12  = s11_hz || (cy12 && s11_hf) || s11_s == 16'd0 || s11_hs;
  assign w12  = s11_ln && s11_ls && s11_he < 8'd14 && (s11_s >> (4'd14 - s11_he[3:0])) == 16'd0;
  logic [15:0] s12_s;
  logic [4:0]  s12_sh;
  logic        s12_z, s12_w;
  logic [2:0]  s12_ty;
  always_ff @(posedge clk) begin
    s12_ty <= s11_ty;
    s12_z  <= z12 || s11_lo && !w12;
    s12_w  <= !z12 && (w12 || s11_hi);
    s12_sh <= s11_sh;
    s12_s  <= s11_s + 16'(cy12 && s11_s[2:0] == 3'd7);
  end

  // s13: r = s 2^(he - 130) = {s, 11 0s} >> 141 - he, held at 2047
  logic [26:0] t13;
  assign t13 = {s12_s, 11'd0} >> s12_sh;
  logic [10:0] s13_r;
  logic [2:0]  s13_ty;
  always_ff @(posedge clk) begin
    s13_ty <= s12_ty;
    s13_r  <= s12_z ? 11'd0 : s12_w || t13[26:11] != 16'd0 ? 11'h7FF : t13[10:0];
  end

  // s14: backexp 2047 - r ; r + (r >> 10)
  logic [10:0] u14;
  assign u14 = s13_ty[1] ? ~s13_r : s13_r;
  logic [10:0] s14_u;
  logic [11:0] s14_v;
  logic [2:0]  s14_ty;
  always_ff @(posedge clk) begin
    s14_ty <= s13_ty;
    s14_u  <= u14;
    s14_v  <= {1'b0, u14} + {11'd0, u14[10]};
  end

  // s15: exp2 r (r + (r >> 10)) >> 11
  logic [22:0] sq15;
  assign sq15 = {12'd0, s14_u} * {11'd0, s14_v};
  // w: E's argument (r or exp2's) picked here , not in s16 (the table and its shift are s16's path)
  logic [10:0] s15_u, s15_w;
  logic [2:0]  s15_ty;
  always_ff @(posedge clk) begin
    s15_ty <= s14_ty;
    s15_u  <= s14_u;
    s15_w  <= s14_ty[0] ? sq15[21:11] : s14_u;
  end

  // s16: E(w) = exp(w & 255) >> (w >> 8)
  logic [10:0] w16;
  assign w16 = s15_w;
  logic [7:0]  s16_v;
  logic [10:0] s16_u;
  logic [2:0]  s16_ty;
  always_ff @(posedge clk) begin
    s16_ty <= s15_ty;
    s16_u  <= s15_u;
    s16_v  <= {w16[7:0] != 8'hFF, EXP[w16[7:0]]} >> w16[10:8];
  end

  // s17: 1 - 3 linear r >> 3 ; 4 5 255 - E ; 6 7 E ; F + (F >> 7)
  logic [10:0] r17;
  logic [7:0]  o17;
  assign r17 = s16_ty[1] ? ~s16_u : s16_u;
  assign o17 = !s16_ty[2] ? (s16_ty == 3'd0 ? 8'd0 : r17[10:3]) : s16_ty[1] ? s16_v : ~s16_v;
  assign f17 = {1'b0, o17} + {8'd0, o17[7]};

`ifndef SYNTHESIS
  // every quad taken and not out is in the pipe or has its factor in, its word's place in the FIFO held till it is out;
  // so neither FIFO can overrun, however many stages the pipe has and whatever in_rdy does
  logic [QLG:0] np;
  always_comb begin
    np = '0;
    for (int i = 0; i < LAT - 1; i++) np = np + (QLG+1)'(sv[i]);
  end
  always_ff @(posedge clk)
    if (!rst) begin
      if (nq != np + nf || nf > nq || nq > (QLG+1)'(D - 1)) $error("crl_fog: the quads in the pipe and the FIFO");
      if (i_rdy && nq > (QLG+1)'(D - 2)) $error("crl_fog: ready w/o a free word");
      if (wp != rp + QLG'(nq) || dp != rp + QLG'(nf)) $error("crl_fog: the FIFO's pointers");
    end
`endif
endmodule
