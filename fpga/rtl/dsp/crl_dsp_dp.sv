// crl_dsp_dp: a true dual port block RAM of D 16 bit words: port 1 writes or reads, port 2 reads. A word one port reads
// in the clock the other writes it isn't defined (no_rw_check): the callers forward, or don't do it. In
// simulation it is garbage.
module crl_dsp_dp #(
  parameter  int D = 512,
  localparam int A = $clog2(D)
) (
  input  logic         clk,
  input  logic         we,
  input  logic [A-1:0] wa,
  input  logic [15:0]  wd,
  output logic [15:0]  wq,
  input  logic         re,
  input  logic [A-1:0] ra,
  output logic [15:0]  rd
);
  (* ramstyle = "M10K, no_rw_check" *) logic [15:0] mem [D] /*verilator public_flat_rw*/;
  always_ff @(posedge clk)
    if (we) mem[wa] <= wd;
    else wq <= mem[wa];
  always_ff @(posedge clk) begin
    if (re) rd <= mem[ra];
`ifndef SYNTHESIS
    if (re && we && wa == ra) rd <= 16'h79B9 ^ ~mem[ra];
`endif
  end
endmodule
