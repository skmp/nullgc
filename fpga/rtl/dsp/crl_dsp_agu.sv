// crl_dsp_agu: ar, ix, wr, cr and the A stage's addresses. D: d_en w/ the instruction's uop, the step's constants are made
// from ix and wr as they are now. A: two steps (ar[a0], ar3), an immediate, or a register for rn. g_*: R's move to
// a register, ra has it at once. ea0 = ar[a0] or the absolute address, ea3 = ar3, both live in A.
module crl_dsp_agu
  import crl_dsp_pkg::*;
(
  input  logic        clk,
  input  logic        rst,
  input  logic        d_en,
  input  uop_t        d,
  input  logic [15:0] d_abs,
  input  logic        a_go,
  input  uop_t        a,
  input  logic [15:0] a_imm,
  output logic [15:0] ea0,
  output logic [15:0] ea3,
  output logic        io0,     // ea0, ea3 are a hardware register's (0xFFxx)
  output logic        io3,
  output logic [15:0] ra,      // register a.sr
  output logic [7:0]  cr,
  // R's write
  input  logic        g_we,
  input  logic [4:0]  g_dr,
  input  logic [15:0] g_d
);
  logic [15:0] ar [4] /*verilator public_flat_rw*/;
  logic [15:0] ix [4] /*verilator public_flat_rw*/;
  logic [15:0] wr [4] /*verilator public_flat_rw*/;
  logic [7:0]  cr_q /*verilator public_flat_rw*/;
  assign cr = cr_q;

  logic [15:0] i0, i1, ds0, dt0, dh0, ds1, dt1, dh1, s0, t0, h0, s1, t1, h1, ab, n0, n1, a0, rf;
  logic [15:0] dc0, dc1, tc0, tc1;
  logic        c0, c1;
  always_comb begin
    unique case (d.k0)
      S_INC: i0 = 16'h0;
      S_DEC: i0 = 16'hFFFF;
      S_IX:  i0 = ix[d.i0];
      S_SUB: i0 = ~ix[d.i0];
    endcase
    i1 = d.k1 ? ix[3] : 16'h0;
  end
  crl_dsp_step u_s0 (.ix(i0), .wr(wr[d.a0]), .p_s(ds0), .p_t(dt0), .p_hot(dh0), .p_c(dc0),
    .s(s0), .c(c0), .t(t0), .hot(h0), .tc(tc0), .ar(a0), .nx(n0));
  crl_dsp_step u_s1 (.ix(i1), .wr(wr[3]), .p_s(ds1), .p_t(dt1), .p_hot(dh1), .p_c(dc1),
    .s(s1), .c(c1), .t(t1), .hot(h1), .tc(tc1), .ar(ar[3]), .nx(n1));

  assign a0  = ar[a.a0];
  assign ea0 = a.ear ? a0 : ab;
  assign ea3 = ar[3];
  always_comb
    unique case (a.sr[3:2])
      2'd0: rf = ar[a.sr[1:0]];
      2'd1: rf = ix[a.sr[1:0]];
      default: rf = wr[a.sr[1:0]];
    endcase
  assign ra = g_we && !g_dr[4] && g_dr[3:0] == a.sr[3:0] ? g_d : rf;

  // of each register by itself: this is late
  logic [3:0] fr;
  logic       fab;
  for (genvar i = 0; i < 4; i++) begin : g_f
    assign fr[i] = ar[i][15:8] == 8'hFF;
  end
  assign io0 = a.ear ? fr[a.a0] : fab;
  assign io3 = fr[3];

  logic iw, ew;
  assign iw = a_go && a.agw;
  assign ew = g_we && !g_dr[4];
  always_ff @(posedge clk) begin
    if (d_en) begin
      s0  <= ds0;
      t0  <= dt0;
      h0  <= dh0;
      tc0 <= dc0;
      c0  <= d.k0 == S_INC || d.k0 == S_SUB;
      s1  <= ds1;
      t1  <= dt1;
      h1  <= dh1;
      tc1 <= dc1;
      c1  <= !d.k1;
      ab  <= d_abs;
      fab <= d_abs[15:8] == 8'hFF;
    end
    for (int i = 0; i < 4; i++) begin
      if (iw && a.dr == 5'(i)) ar[i] <= a_imm;
      else if (ew && g_dr[3:0] == 4'(i)) ar[i] <= g_d;
      else if (a_go && a.s0 && a.a0 == 2'(i)) ar[i] <= n0;
      else if (a_go && a.s1 && i == 3) ar[i] <= n1;
      if (iw && a.dr == 5'(4 + i)) ix[i] <= a_imm;
      else if (ew && g_dr[3:0] == 4'(4 + i)) ix[i] <= g_d;
      if (iw && a.dr == 5'(8 + i)) wr[i] <= a_imm;
      else if (ew && g_dr[3:0] == 4'(8 + i)) wr[i] <= g_d;
    end
    if (iw && a.dr[4]) cr_q <= a_imm[7:0];
    else if (g_we && g_dr == 5'h12) cr_q <= g_d[7:0];
    if (rst) begin
      for (int i = 0; i < 4; i++) begin
        ar[i] <= '0;
        ix[i] <= '0;
        wr[i] <= '1;
      end
      cr_q <= '1;
    end
  end
endmodule
