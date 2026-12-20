// crl_glue_lint: the quad stream (RTL.md 4.6), the fog stream (4.17) and the pe input (4.8) wired unit to unit ,
// tsp_att -> tev -> fog -> pe , at
// the default parameters ; lint only (glue_lint) : a field width one unit changes alone is a WIDTH warning here
// (crl_fit sets the units side by side , its ports don't meet)
module crl_glue_lint (
  input  logic         clk,
  input  logic         rst,
  output logic [255:0] g_o
);
  logic          q_v, q_rdy, q_pez, q_eot, q_lp, t_v, t_rdy, t_pez, t_eot, t_lp;
  logic [5:0]    q_prim, t_prim;
  logic [1:0]    q_slot, t_slot;
  logic [3:0]    q_qx, q_r, q_m, q_fm, q_sm, t_qx, t_r, t_mask;
  logic [9:0]    q_tile, t_tile;
  logic [95:0]   q_z, t_z;
  logic [143:0]  q_zf;
  logic [255:0]  q_clr;
  logic [127:0]  t_c;
  logic [23:0]   t_zf;
  logic          f_v, f_rdy, f_pez, f_eot, f_lp;
  logic [5:0]    f_prim;
  logic [1:0]    f_slot;
  logic [3:0]    f_qx, f_r, f_m;
  logic [127:0]  f_c;
  logic [95:0]   f_z;
  logic [8:0]    f_f;
  /* verilator lint_off PINMISSING */
  crl_tsp_att u_att (
    .clk(clk), .rst(rst), .q_v(q_v), .q_rdy(q_rdy), .q_prim(q_prim), .q_slot(q_slot), .q_qx(q_qx), .q_r(q_r),
    .q_tile(q_tile), .q_m(q_m), .q_fm(q_fm), .q_sm(q_sm), .q_pez(q_pez), .q_eot(q_eot), .q_lastp(q_lp), .q_z(q_z),
    .q_zf(q_zf), .q_clr(q_clr)
  );
  crl_tev u_tev (
    .clk(clk), .rst(rst), .q_v(q_v), .q_rdy(q_rdy), .q_prim(q_prim), .q_slot(q_slot), .q_qx(q_qx), .q_r(q_r),
    .q_tile(q_tile), .q_m(q_m), .q_fm(q_fm), .q_sm(q_sm), .q_pez(q_pez), .q_eot(q_eot), .q_lp(q_lp), .q_z(q_z),
    .q_zf(q_zf), .q_clr(q_clr), .o_v(t_v), .o_rdy(t_rdy), .o_prim(t_prim), .o_slot(t_slot), .o_qx(t_qx), .o_r(t_r),
    .o_tile(t_tile), .o_mask(t_mask), .o_pez(t_pez), .o_eot(t_eot), .o_lp(t_lp), .o_c(t_c), .o_z(t_z), .o_zf(t_zf)
  );
  crl_fog u_fog (
    .clk(clk), .rst(rst), .i_v(t_v), .i_rdy(t_rdy), .i_prim(t_prim), .i_slot(t_slot), .i_qx(t_qx), .i_r(t_r),
    .i_tile(t_tile), .i_mask(t_mask), .i_pez(t_pez), .i_eot(t_eot), .i_lp(t_lp), .i_c(t_c), .i_z(t_z), .i_zf(t_zf),
    .in_v(f_v), .in_rdy(f_rdy), .in_prim(f_prim), .in_slot(f_slot), .in_qx(f_qx), .in_r(f_r), .in_m(f_m), .in_c(f_c),
    .in_z(f_z), .in_f(f_f), .in_pez(f_pez), .in_lp(f_lp), .in_eot(f_eot)
  );
  crl_pe4 u_pe (
    .clk(clk), .rst(rst), .in_v(f_v), .in_rdy(f_rdy), .in_prim(f_prim), .in_slot(f_slot), .in_qx(f_qx), .in_r(f_r),
    .in_m(f_m), .in_c(f_c), .in_z(f_z), .in_f(f_f), .in_pez(f_pez), .in_lp(f_lp), .in_eot(f_eot)
  );
  /* verilator lint_on PINMISSING */
  assign g_o = '0;
endmodule
