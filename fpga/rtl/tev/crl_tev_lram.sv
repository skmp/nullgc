// crl_tev_lram: a small RAM with one write port and NR asynchronous read ports, each read port its own copy (an MLAB,
// crl_mlab). The TEV's per slot state (stages, konst, swap tables) and its colour register file (docs/fpga/RTL.md
// 3.4). A read in the clock of a write returns the old word.
module crl_tev_lram #(
  parameter int W  = 8,
  parameter int D  = 32,
  parameter int NR = 1,
  localparam int A = $clog2(D)
) (
  input  logic          clk,
  input  logic          we,
  input  logic [A-1:0]  wa,
  input  logic [W-1:0]  wd,
  input  logic [NR*A-1:0] ra,
  output logic [NR*W-1:0] rd
);
  for (genvar i = 0; i < NR; i++) begin : g_p
    crl_mlab #(.W(W), .D(D)) u_m (
      .clk(clk), .we(we), .wa(wa), .wd(wd), .ra(ra[i*A +: A]), .rd(rd[i*W +: W])
    );
  end
endmodule
