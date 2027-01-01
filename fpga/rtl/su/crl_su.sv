// crl_su: triangle setup (docs/fpga/SETUP.md): a compact prim (2.1) and its draw's counts and scissor offset -> its
// quads of the setup store (RTL.md 4.1), the bits of gx_prim_setup (mdl_suc.cpp suc_setup). The vertices come from memory
// through a cache of VS. Quads of a prim come in any order but the last (o_last); o_we says which halves of a quad (words
// 0-1 , 2-3) are written, the other may hold another plane's words.
// STRIPS: w/ j_new the job's box is the scissor and crl_su_geo makes the prim's own ; b_err (a clock): it misses the tile j_xy.
module crl_su #(
  parameter  int VS = 16,
  parameter int STRIPS = 0,
  parameter int VL = $clog2(VS)
) (
  input  logic         clk,
  input  logic         rst,
  input  logic         inval,    // the vertices changed (only while idle)
  input  logic [27:0]  vbase,    // PRIM_BASE
  input  logic         j_v,
  output logic         j_rdy,
  input  logic [127:0] j_p,
  input  logic [5:0]   j_slot,
  input  logic [1:0]   j_nc,
  input  logic [3:0]   j_nt,
  input  logic         j_tz,     // j_nt 0 and the state has texture requests: the flags say one coordinate, 0 everywhere (TC0)
  input  logic         j_qo,
  input  logic [10:0]  j_ox,
  input  logic [10:0]  j_oy,
  input  logic         j_new,
  input  logic [9:0]   j_xy,     // {ty , tx}
  output logic         rq_v,
  input  logic         rq_rdy,
  output logic [27:0]  rq_a,
  output logic [5:0]   rq_n,
  input  logic         rv_v,
  output logic         rv_rdy,
  input  logic [127:0] rv_d,
  output logic         o_v,
  input  logic         o_rdy,
  output logic [5:0]   o_slot,
  output logic [5:0]   o_q,
  output logic [1:0]   o_we,
  output logic [127:0] o_d,
  output logic         o_last,
  output logic         b_err,
  output logic [24:0]  b_errd,   // its state header , tile
  output logic         idle
);
  logic             q_v, q_pop, rd_done, fin, g_rdy, g_st, g_v, m_v, m_pop, h_done;
  logic [3*VL+12:0] q_d;
  logic [5:0]       fd, wp, rp, sl_d;
  logic [2:0]       cx_a, sl_a;
  logic [98:0]      cx_d;
  logic [VL+3:0]    vr_a;
  logic [63:0]      vr_d, t_d, h_d;
  logic [1:0]       g_i, t_v;
  logic [13:0]      m_d;
  logic [9:0]       e_tag;
  logic [80:0]      e_d;
  logic [3:0]       hw, wj, w_a, v_a;
  logic [4:0]       h_a;
  logic [30:0]      w0_d;
  logic [25:0]      w1_d;
  logic [31:0]      v_d;
  assign fin = o_v && o_rdy && o_last;
  crl_su_vc #(.VS(VS), .STRIPS(STRIPS)) u_vc (.clk, .rst, .inval, .vbase, .j_v, .j_rdy, .j_p, .j_slot, .j_nc, .j_nt, .j_tz, .j_qo, .j_ox, .j_oy,
    .j_new, .j_xy, .rq_v, .rq_rdy, .rq_a, .rq_n, .rv_v, .rv_rdy, .rv_d, .q_v, .q_pop, .q_d, .fd, .rd_done, .fin, .cx_a, .cx_d, .sl_a, .sl_d,
    .vr_a, .vr_d, .idle);
  crl_su_rd #(.VS(VS)) u_rd (.clk, .rst, .q_v, .q_pop, .q_d, .fd, .rd_done, .vr_a, .vr_d, .g_rdy, .g_st, .g_v, .g_i, .m_v,
    .m_d, .m_pop, .t_v, .t_d);
  crl_su_geo #(.STRIPS(STRIPS)) u_geo (.clk, .rst, .g_rdy, .g_st, .g_v, .g_i, .g_xy(vr_d[31:0]), .cx_a, .cx_d, .hw, .h_done, .h_a, .h_d, .wj,
    .w_a, .w0_d, .w1_d, .o_a(v_a), .o_d(v_d), .b_err, .b_errd);
  crl_su_op u_op (.clk, .rst, .m_v, .m_d, .m_pop, .t_v, .t_d, .wp, .rp, .e_tag, .e_d);
  crl_su_pl u_pl (.clk, .rst, .wp, .rp, .e_tag, .e_d, .hw, .h_done, .h_a, .h_d, .wj, .w_a, .w0_d, .w1_d, .v_a, .v_d, .sl_a,
    .sl_d, .o_v, .o_rdy, .o_slot, .o_q, .o_we, .o_d, .o_last);
endmodule
