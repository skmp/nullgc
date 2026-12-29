// crl_de10_term: between crl_board's F2SDRAM master and the FPGA-to-SDRAM port (docs/fpga/BOARD.md 9): a reset
// never cuts an Avalon burst. The port has no reset of its own that Linux can use, and a burst left half done hangs
// it till the HPS resets (polly2-rtl's mister/ note). Out of reset it is wires. While rst (and after it, till done)
// the slave side waits and sees no read data, and the port side: the command that was waiting when rst came is
// kept up till taken (a write w/ no byte enabled), the rest of a write burst goes out w/ no byte enabled, and the
// read beats still due are counted off. rst is synchronous to clk (crl_board_rsync). quiet: no command kept up, no
// write beat or read beat due (crl_de10_csw stops the clock only then, w/ rst held; a register, as crl_de10_csw
// samples it on its own clock).
// AW, DW: the port's word address and data bits (28 and 128: 16-byte words; the DSP's 29 and 64).
// After polly2-rtl mister/ (the reason, and the port's 128-bit Avalon side: 28-bit 16-byte word address, 8-bit burst
// count); written for this board.
module crl_de10_term #(
  parameter int AW = 28,
  parameter int DW = 128
) (
  input  logic              clk,
  input  logic              rst,
  // crl_board's master
  input  logic [AW-1:0]     s_a,
  input  logic [7:0]        s_n,
  input  logic              s_rd,
  input  logic              s_wr,
  input  logic [DW-1:0]     s_wd,
  input  logic [DW/8-1:0]   s_be,
  output logic              s_wait,
  output logic              s_rv,
  output logic [DW-1:0]     s_rd_d,
  // the port
  output logic [AW-1:0]     m_a,
  output logic [7:0]        m_n,
  output logic              m_rd,
  output logic              m_wr,
  output logic [DW-1:0]     m_wd,
  output logic [DW/8-1:0]   m_be,
  input  logic              m_wait,
  input  logic              m_rv,
  input  logic [DW-1:0]     m_rd_d,
  output logic              quiet
);
  logic        dr;       // draining (after the clock rst is first seen)
  logic        own;      // the port is ours
  logic        u;        // last clock's command not taken
  logic        pend, pc; // the command kept up while draining
  logic [AW-1:0] pa;
  logic [7:0]  pn;
  logic        prd, pwr;
  logic [7:0]  wc;       // write beats left in the burst
  logic [11:0] rc;       // read beats due
  logic        idle;     // nothing kept up, nothing due
  logic        tk;
  logic [7:0]  wcn;
  logic [11:0] rcn;

  assign own = dr || rst;
  assign pc = dr ? pend : u;
  always_comb begin
    if (!own) begin
      {m_a, m_n, m_rd, m_wr, m_wd, m_be} = {s_a, s_n, s_rd, s_wr, s_wd, s_be};
    end else begin
      m_a = pa;
      m_n = pn;
      m_rd = pc && prd;
      m_wr = (pc && pwr) || (!pc && wc != 8'd0);
      m_wd = '0;
      m_be = '0;
    end
  end
  assign s_wait = m_wait || own;
  assign s_rv = m_rv && !own;
  assign s_rd_d = m_rd_d;
  assign tk = (m_rd || m_wr) && !m_wait;
  // a burst's first write beat sets the count; a read's beats are due from its command
  assign wcn = tk && m_wr ? (wc != 8'd0 ? wc - 1'b1 : m_n - 1'b1) : wc;
  assign rcn = rc + (tk && m_rd ? 12'(m_n) : 12'd0) - (m_rv ? 12'd1 : 12'd0);

  // from the counts' registers, not wcn and rcn (m_wait is late): the drain is over a clock or two after its last beat
  assign idle = !pc && wc == 8'd0 && rc == 12'd0;

  always_ff @(posedge clk) begin
    if (!own) begin
      u <= (s_rd || s_wr) && m_wait;
      if (s_rd || s_wr) {pa, pn, prd, pwr} <= {s_a, s_n, s_rd, s_wr};
    end else begin
      u <= 1'b0;
      pend <= pc && !tk;
      dr <= rst || !idle;
    end
    wc <= wcn;
    rc <= rcn;
    quiet <= idle;
  end
  // power up: idle (the FPGA's registers come up 0)
  initial begin
    dr = 1'b0;
    u = 1'b0;
    pend = 1'b0;
    wc = 8'd0;
    rc = 12'd0;
    quiet = 1'b1;
  end
endmodule
