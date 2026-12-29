// crl_de10_csw: the core clock's switch sequencer (docs/fpga/BOARD.md 9.4), on the board's fixed 50 MHz clock
// (FPGA_CLK2_50): crl_de10's core clock is one of two outputs of a PLL (one VCO: the base, the overclock) through the
// hard clock control block, a clkselect (not glitch free between its inputs) then a clkena (its enable register on
// the falling edge: the clock stops and starts w/o a runt pulse). When the CLK register's select (sel_a, from clk)
// differs from the running one: crl_core's reset asked (rq) and held N_RST clocks, then the F2SDRAM terminator quiet
// (quiet_a: no command, write beat or read beat due, from clk), the clkena off (ena) for N_OFF clocks, the clkselect
// flipped (sel) and N_SEL clocks for its output to settle behind the gate, the clkena on and N_ON clocks of the new
// clock w/ the reset still held, then the reset released (crl_board_rsync holds it 16 more core clocks). busy reads
// back in CLK. The select and the quiet bit come through 2-flop synchronizers; the power up state is the base clock,
// running (the clkena's enable register powers up high). After polly2-rtl polly2-de10nano/rtl/sys_top.v's
// clk_switch_cnt (the reset window around the flip) and polly2-de10nano/plls/switch (the clkselect + clkena pair).
// The HDMI output's clock (1080p's 148.5 MHz, 480p's and 576p's 27: two outputs of its PLL, a control block of their own) has a second
// one (BOARD.md 9.9): HDMI_MODE's select, the raster's reset, and quiet_a says the ADV7513 is powered down (crl_de10_adv,
// on this clock). The clock it leaves or goes to may be slower than this one: N_RST, N_OFF and N_ON are long enough for a
// few of its clocks. W: that one's select is 2 bits, the mode: bit 0 the clock, bit 1 576p for 480p at the same 27 MHz: the
// same steps (the raster starts over, the ADV7513 gets the other table), the clkselect just doesn't move. Its bits may be seen
// a clock apart: that starts a switch, and sel is loaded long after.
module crl_de10_csw #(
  parameter int N_RST = 16,
  parameter int N_OFF = 8,
  parameter int N_SEL = 16,
  parameter int N_ON  = 16,
  parameter int W     = 1
) (
  input  logic         clk,      // 50 MHz
  input  logic [W-1:0] sel_a,    // CLK's select (clk, asynchronous here)
  input  logic         quiet_a,  // crl_de10_term idle (clk, asynchronous here)
  output logic [W-1:0] sel,      // the clkselect's (bit 0)
  output logic         ena,      // the clkena's
  output logic         rq,       // crl_core's reset asked
  output logic         busy
);
  typedef enum logic [2:0] {S_IDLE, S_RST, S_QUIET, S_OFF, S_SEL, S_ON} st_t;
  st_t st;
  logic [W-1:0] s1, ss;
  logic [1:0] qs;
  logic [5:0] n;
  assign busy = st != S_IDLE;
  always_ff @(posedge clk) begin
    s1 <= sel_a;
    ss <= s1;
    qs <= {qs[0], quiet_a};
    if (n != 6'd0) n <= n - 1'b1;
    case (st)
      S_IDLE:
        if (ss != sel) begin
          rq <= 1'b1;
          n <= 6'(N_RST);
          st <= S_RST;
        end
      S_RST: if (n == 6'd0) st <= S_QUIET;
      S_QUIET:
        if (qs[1]) begin
          ena <= 1'b0;
          n <= 6'(N_OFF);
          st <= S_OFF;
        end
      S_OFF:
        if (n == 6'd0) begin
          sel <= ss;
          n <= 6'(N_SEL);
          st <= S_SEL;
        end
      S_SEL:
        if (n == 6'd0) begin
          ena <= 1'b1;
          n <= 6'(N_ON);
          st <= S_ON;
        end
      default:
        if (n == 6'd0) begin
          rq <= 1'b0;
          st <= S_IDLE;
        end
    endcase
  end
  // power up: the base clock running, no reset asked
  initial begin
    st = S_IDLE;
    s1 = '0;
    ss = '0;
    qs = '0;
    n = '0;
    sel = '0;
    ena = 1'b1;
    rq = 1'b0;
  end
endmodule
