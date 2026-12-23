// crl_de10_dsp: the audio DSP on the board (docs/fpga/DSP.md 9): crl_dsp_top between crl_board's registers (dsp_*, on h_clk) and an
// F2SDRAM port of its own (64 bits, on clk: the port's FIFOs do that crossing), a terminator before it as crl_board's has
// (crl_de10_term: a reset never cuts a burst). The core clock's switch neither resets it nor stops its clock; h_clk may stop
// for that while a request waits.
module crl_de10_dsp #(
  parameter logic [31:0] GUEST_TOP = 32'h35800000,
  parameter logic [31:0] ARAM_BASE = 32'h33000000
) (
  input  logic        h_clk,
  input  logic        h_rst,
  input  logic        h_v,
  input  logic        h_we,
  input  logic [3:0]  h_a,
  input  logic [31:0] h_d,
  output logic        h_ack,
  output logic [31:0] h_q,
  output logic        h_irq,
  output logic [7:0]  h_st,
  // the port
  input  logic        clk,
  input  logic        rst,
  output logic [28:0] m_a,
  output logic [7:0]  m_n,
  output logic        m_rd,
  output logic        m_wr,
  output logic [63:0] m_wd,
  output logic [7:0]  m_be,
  input  logic        m_wait,
  input  logic        m_rv,
  input  logic [63:0] m_rd_d
);
  logic [28:0] a;
  logic [7:0]  n, be;
  logic        rd, wr, w, rv, tq;
  logic [63:0] wd, q;
  crl_dsp_top #(.GUEST_TOP(GUEST_TOP), .ARAM_BASE(ARAM_BASE)) u_dsp (
    .h_clk(h_clk), .h_rst(h_rst), .h_v(h_v), .h_we(h_we), .h_a(h_a), .h_d(h_d), .h_ack(h_ack), .h_q(h_q), .h_irq(h_irq),
    .h_st(h_st), .clk(clk), .rst(rst), .mem_a(a), .mem_n(n), .mem_rd(rd), .mem_wr(wr), .mem_wd(wd), .mem_be(be),
    .mem_wait(w), .mem_rv(rv), .mem_q(q)
  );
  crl_de10_term #(.AW(29), .DW(64)) u_term (
    .clk(clk), .rst(rst), .s_a(a), .s_n(n), .s_rd(rd), .s_wr(wr), .s_wd(wd), .s_be(be), .s_wait(w), .s_rv(rv),
    .s_rd_d(q), .m_a(m_a), .m_n(m_n), .m_rd(m_rd), .m_wr(m_wr), .m_wd(m_wd), .m_be(m_be), .m_wait(m_wait), .m_rv(m_rv),
    .m_rd_d(m_rd_d), .quiet(tq)
  );
endmodule
