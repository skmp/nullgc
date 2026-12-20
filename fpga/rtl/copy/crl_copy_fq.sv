// crl_copy_fq: the copy's read beat FIFO (docs/fpga/RTL.md 6.11): 32 beats, show-ahead, an async read (MLAB, not
// M10K: the unit's M10K are the ring and the gamma ROM). Quartus takes the MLAB from ramstyle (w/o it Quartus
// leaves an async read memory in registers: 1,820 ALMs); yosys' flow has no MLAB style, so the read pointer is kept
// in Gray code (a LUT level on the address) and yosys can't merge it into a registered (M10K) read port, which it
// does w/ a binary pointer (4 M10K). The master issues a read only w/ room for all its beats.
module crl_copy_fq (
  input  logic         clk,
  input  logic         rst,
  input  logic         push,
  input  logic [127:0] d,
  input  logic         pop,
  output logic         v,
  output logic [127:0] q
);
  (* ramstyle = "MLAB, no_rw_check" *) logic [127:0] mem [32];
  logic [4:0]   wp, rp, rg;
  logic [5:0]   n;
  always_ff @(posedge clk) begin
    if (push) mem[wp] <= d;
    if (rst) begin
      wp <= '0;
      rg <= '0;
      n  <= '0;
    end else begin
      if (push) wp <= wp + 5'd1;
      if (pop) rg <= (rp + 5'd1) ^ ((rp + 5'd1) >> 1);
      n <= n + 6'(push) - 6'(pop);
    end
  end
  always_comb
    for (int k = 0; k < 5; k++) rp[k] = ^(rg >> k);
  assign v = n != 6'd0;
  assign q = mem[rp];
`ifndef SYNTHESIS
  always_ff @(posedge clk)
    if (!rst && push && !pop && n == 6'd32) $error("crl_copy_fq: overflow");
`endif
endmodule
