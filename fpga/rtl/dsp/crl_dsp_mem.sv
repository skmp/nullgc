// crl_dsp_mem: data memory: DRAM, 4K words, even and odd ones apart so that a DMA moves 32 bits a clock, and the
// coefficient ROM, 2K. Each is there twice, once for each load: M10Ks for the muxes of the hardware's 1K banks. Two loads in the same 1K are one, at the first's address (docs/hw/DSP.md). A
// reads: the data is there in R. The store writes in E; loads that read in the clocks before that are forwarded: from w
// (the store is in E while the load is in R) or from wq (it was a clock before). DMA goes through the stores' port when
// there is no store; what it hasn't moved yet can't be touched (programs run behind a DMA, at the original's
// speed: 32 bits a clock).
module crl_dsp_mem (
  input  logic        clk,
  input  logic        ld0,
  input  logic        ld1,
  input  logic        lsw,
  input  logic        ssw,
  input  logic        st,
  input  logic [15:0] ea0,
  input  logic [15:0] ea3,
  input  logic        ea0_io,  // they are of a hardware register
  input  logic        ea3_io,
  input  logic        r_hold,
  output logic [15:0] m1,      // in R
  output logic [15:0] m2,
  input  logic [15:0] io,      // a hardware register's value, for a load that asks for one
  output logic        a_io0,   // in A: load 1, load 2, the store are of a hardware register
  output logic        a_io1,
  output logic        a_ios,
  output logic [15:0] sa,      // in A: the store's address
  output logic        a_io3,   // it ends in 3
  output logic [7:0]  a_ioa,   // in A and R: the register to read
  output logic [7:0]  r_ioa,
  // stores: r_st, e_st valid in R and E
  output logic [15:0] r_sta,
  input  logic        r_st,
  input  logic        e_st,
  input  logic [15:0] e_sta,
  input  logic [15:0] w,
  input  logic [15:0] wq,
  // a dma that isn't over: what is still to come is in DRAM's blocks of 32 bytes dp_a to dp_e (dp_w: past the end of
  // DRAM and round). a_dma: A's instruction touches one
  input  logic        dp_v,
  input  logic [7:0]  dp_a,
  input  logic [7:0]  dp_e,
  input  logic        dp_w,
  output logic        a_dma,
  // dma: a word pair, dm_q a clock after a read
  input  logic        dm_v,
  output logic        dm_rdy,
  input  logic        dm_we,
  input  logic [10:0] dm_a,
  input  logic [31:0] dm_d,
  output logic [31:0] dm_q,
  // the coefficient ROM's load port
  input  logic        cf_we,
  input  logic [10:0] cf_a,
  input  logic [15:0] cf_d
);
  logic [15:0] l0;
  assign l0 = lsw ? ea3 : ea0;
  assign sa = ssw ? ea3 : ea0;

  assign a_io0 = ld0 && (lsw ? ea3_io : ea0_io);
  assign a_io1 = ld1 && ea3_io;
  assign a_ios = ssw ? ea3_io : ea0_io;

  assign a_io3 = (a_io0 && l0[3:0] == 4'h3) || (a_io1 && ea3[3:0] == 4'h3);
  assign a_ioa = a_io0 ? l0[7:0] : ea3[7:0];

  logic u0, u3, g0, g3, s0, s3;
  assign g0    = ea0[11:4] >= dp_a;
  assign g3    = ea3[11:4] >= dp_a;
  assign s0    = ea0[11:4] <= dp_e;
  assign s3    = ea3[11:4] <= dp_e;
  assign u0    = (ld0 && !lsw) || (st && !ssw);
  assign u3    = ld1 || (ld0 && lsw) || (st && ssw);
  assign a_dma = dp_v && ((u0 && ea0[15:12] == 4'd0 && (dp_w ? g0 || s0 : g0 && s0)) || (u3 && ea3[15:12] == 4'd0 && (dp_w ? g3 || s3 : g3 && s3)));

  // stores
  logic e_dram /*verilator public_flat_rd*/;
  assign e_dram = e_st && e_sta[15:12] == 4'd0;
  assign dm_rdy = !e_dram;
  logic        we0, we1;
  logic [10:0] wa;
  logic [15:0] wh, wl, p0, p1, q0, q1, cp, cq;
  assign we0 = e_dram ? !e_sta[0] : dm_v && dm_we;
  assign we1 = e_dram ? e_sta[0] : dm_v && dm_we;
  assign wa  = e_dram ? e_sta[11:1] : dm_a;
  assign wh  = e_dram ? w : dm_d[31:16];
  assign wl  = e_dram ? w : dm_d[15:0];
  crl_dsp_dp #(.D(2048)) u_p0 (.clk, .we(we0), .wa, .wd(wh), .wq(dm_q[31:16]), .re(!r_hold), .ra(l0[11:1]), .rd(p0));
  crl_dsp_dp #(.D(2048)) u_p1 (.clk, .we(we1), .wa, .wd(wl), .wq(dm_q[15:0]), .re(!r_hold), .ra(l0[11:1]), .rd(p1));
  crl_dsp_ram #(.W(16), .D(2048)) u_q0 (.clk, .we(we0), .wa, .wd(wh), .re(!r_hold), .ra(ea3[11:1]), .rd(q0));
  crl_dsp_ram #(.W(16), .D(2048)) u_q1 (.clk, .we(we1), .wa, .wd(wl), .re(!r_hold), .ra(ea3[11:1]), .rd(q1));
  crl_dsp_ram #(.W(16), .D(2048)) u_cp (.clk, .we(cf_we), .wa(cf_a), .wd(cf_d), .re(!r_hold), .ra(l0[10:0]), .rd(cp));
  crl_dsp_ram #(.W(16), .D(2048)) u_cq (.clk, .we(cf_we), .wa(cf_a), .wd(cf_d), .re(!r_hold), .ra(ea3[10:0]), .rd(cq));

  // R: where each load's word is: memory (even, odd), the coefficients, a register; or a store's, or nowhere
  typedef enum logic [1:0] { F_M, F_W, F_WQ, F_0 } fw_t;
  function automatic logic [1:0] src(input logic [15:0] a);
    return a[15:12] == 4'd0 ? {1'b0, a[0]} : a[15:11] == 5'h02 ? 2'd2 : 2'd3;
  endfunction
  logic [1:0]  s0q, s3q;
  fw_t         f0, f3;
  logic        one;
  logic [15:0] v0, v1;
  always_ff @(posedge clk)
    if (!r_hold) begin
      s0q   <= src(l0);
      s3q   <= src(ea3);
      r_ioa <= a_ioa;
      one   <= ea0[15:10] == ea3[15:10];
      // the store in R now is in E then, the one in E now in wq
      if (l0[15:12] == 4'd0) f0 <= r_st && l0[11:0] == r_sta[11:0] && r_sta[15:12] == 4'd0 ? F_W : e_dram && l0[11:0] == e_sta[11:0] ? F_WQ : F_M;
      else f0 <= l0[15:11] == 5'h02 || a_io0 ? F_M : F_0;
      if (ea3[15:12] == 4'd0) f3 <= r_st && ea3[11:0] == r_sta[11:0] && r_sta[15:12] == 4'd0 ? F_W : e_dram && ea3[11:0] == e_sta[11:0] ? F_WQ : F_M;
      else f3 <= ea3[15:11] == 5'h02 || a_io1 ? F_M : F_0;
      r_sta <= sa;
    end
  always_comb begin
    unique case (s0q)
      2'd0: v0 = p0;
      2'd1: v0 = p1;
      2'd2: v0 = cp;
      2'd3: v0 = io;
    endcase
    unique case (s3q)
      2'd0: v1 = q0;
      2'd1: v1 = q1;
      2'd2: v1 = cq;
      2'd3: v1 = io;
    endcase
    unique case (f0)
      F_M:  m1 = v0;
      F_W:  m1 = w;
      F_WQ: m1 = wq;
      F_0:  m1 = 16'h0;
    endcase
    unique case (one ? f0 : f3)
      F_M:  m2 = one ? v0 : v1;
      F_W:  m2 = w;
      F_WQ: m2 = wq;
      F_0:  m2 = 16'h0;
    endcase
  end
endmodule
