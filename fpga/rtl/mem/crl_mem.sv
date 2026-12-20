// crl_mem: the DDR3 side of r0 (docs/fpga/RTL.md 6.13): the F2SDRAM port's arbiter (crl_mem_arb) and the tile engine
// (crl_mem_te). Masters (4.11): 0 the board's VI (read), 1 the tile engine (inside: m_*[1] are not used), 2 tex_l1
// (read), 3 the cp, 4 the copy. The port (av_*) is polly2's sysmem vbuf through f2sdram_safe_terminator (the board's
// top): av_a the 16-byte word address (phys >> 4). No model function: bytes move unchanged; the tile engine's words
// are mdl_tile_get's pending rule and mdl_tile_flush. Latency: a command one clock to the port, a read beat one
// clock back; a beat a clock both ways. gate (the cp's SOFT_RESET, 6.12): tex_l1 and the copy get no new burst (a
// write burst goes on to its last beat). idle: no read burst of masters 1-4 outstanding (the VI's run on), no write
// beat held or burst open, the tile engine free (the gate waits for it before the units' reset); beat: a beat moved
// on the port (PERF 31).
// after polly2-rtl mister/sysmem.sv (the vbuf port)
module crl_mem #(
  parameter int NM = 5,
  parameter int RQ = 16,
  parameter int SF = 256
) (
  input  logic                   clk,
  input  logic                   rst,
  // masters
  input  logic [NM-1:0]          m_rd,
  input  logic [NM-1:0]          m_wr,
  input  logic [NM-1:0][31:0]    m_a,
  input  logic [NM-1:0][7:0]     m_n,
  input  logic [NM-1:0][127:0]   m_wd,
  input  logic [NM-1:0][15:0]    m_be,
  input  logic                   gate,
  output logic [NM-1:0]          m_wait,
  output logic [NM-1:0]          m_rv,
  output logic [127:0]           m_rd_d,
  output logic                   wr_idle,
  output logic                   idle,
  output logic                   beat,
  // the tile engine (cp)
  input  logic [31:0]            efb_base,
  input  logic                   te_v,
  output logic                   te_rdy,
  input  logic [1:0]             te_op,
  input  logic [8:0]             te_t,
  input  logic                   te_c,
  input  logic                   te_z,
  input  logic [23:0]            te_cm,
  input  logic [23:0]            te_cv,
  input  logic [23:0]            te_zv,
  output logic                   te_tbf,
  output logic                   te_done,
  output logic                   te_sc,
  output logic                   te_sz,
  // the pe's other buffer
  output logic                   tb_re,
  output logic                   tb_we,
  output logic                   tb_z,
  output logic [7:0]             tb_a,
  output logic [127:0]           tb_wd,
  input  logic [127:0]           tb_rd,
  input  logic                   tb_cw,
  input  logic                   tb_zw,
  // the port
  output logic [27:0]            av_a,
  output logic [7:0]             av_n,
  output logic                   av_rd,
  output logic                   av_wr,
  output logic [127:0]           av_wd,
  output logic [15:0]            av_be,
  input  logic                   av_wait,
  input  logic                   av_rv,
  input  logic [127:0]           av_rd_d
);
  logic [NM-1:0]          a_rd, a_wr, a_mw;
  logic [NM-1:0][31:0]    a_a;
  logic [NM-1:0][7:0]     a_n;
  logic [NM-1:0][127:0]   a_wd;
  logic [NM-1:0][15:0]    a_be;
  logic                   t_rd, t_wr;
  logic [31:0]            t_a;
  logic [7:0]             t_n;
  logic [127:0]           t_wd;
  logic [15:0]            t_be;
  logic                   nv_idle;

  always_comb begin
    a_rd     = m_rd;
    a_wr     = m_wr;
    a_a      = m_a;
    a_n      = m_n;
    a_wd     = m_wd;
    a_be     = m_be;
    a_rd[1]  = t_rd;
    a_wr[1]  = t_wr;
    a_a[1]   = t_a;
    a_n[1]   = t_n;
    a_wd[1]  = t_wd;
    a_be[1]  = t_be;
  end

  crl_mem_arb #(.NM(NM), .RQ(RQ), .WRM(NM'(5'b11010))) u_arb (
    .clk(clk), .rst(rst), .m_rd(a_rd), .m_wr(a_wr), .m_a(a_a), .m_n(a_n), .m_wd(a_wd), .m_be(a_be),
    .gate(gate), .m_wait(m_wait), .m_rv(m_rv), .m_rd_d(m_rd_d), .wr_idle(wr_idle), .nv_idle(nv_idle), .beat(beat),
    .o_mw(a_mw),
    .av_a(av_a), .av_n(av_n), .av_rd(av_rd), .av_wr(av_wr), .av_wd(av_wd), .av_be(av_be), .av_wait(av_wait),
    .av_rv(av_rv), .av_rd_d(av_rd_d)
  );

  crl_mem_te #(.SF(SF)) u_te (
    .clk(clk), .rst(rst), .efb_base(efb_base), .te_v(te_v), .te_rdy(te_rdy), .te_op(te_op), .te_t(te_t),
    .te_c(te_c), .te_z(te_z), .te_cm(te_cm), .te_cv(te_cv), .te_zv(te_zv), .te_tbf(te_tbf), .te_done(te_done),
    .te_sc(te_sc), .te_sz(te_sz), .tb_re(tb_re), .tb_we(tb_we), .tb_z(tb_z), .tb_a(tb_a), .tb_wd(tb_wd),
    .tb_rd(tb_rd), .tb_cw(tb_cw), .tb_zw(tb_zw), .m_rd(t_rd), .m_wr(t_wr), .m_a(t_a), .m_n(t_n), .m_wd(t_wd),
    .m_be(t_be), .m_wait(m_wait[1]), .m_rv(m_rv[1]), .m_rd_d(m_rd_d), .o_mw(a_mw[1])
  );

  assign idle = nv_idle && wr_idle && te_rdy;
endmodule
