// crl_tex_filt_tlut: the palette RAM, 4096 entries x 16 bits (CACHES.md 7), COPIES copies of PORTS read ports each
// (registered reads, a read a port a clock; every write goes to every copy). PORTS 1: crl_sdp, an M10K a 512 x 16 of
// a copy (8 a copy). PORTS 2: true dual port, the write takes port A's clock (TLUT loads and sampling never overlap,
// the cp's barrier): Quartus makes it one M10K block a 512 x 16, yosys (simple dual port M10K only) two.
module crl_tex_filt_tlut #(
  parameter int COPIES = 4,
  parameter int PORTS  = 1,
  localparam int R = COPIES * PORTS
) (
  input  logic          clk,
  input  logic          we,
  input  logic [11:0]   wa,
  input  logic [15:0]   wd,
  input  logic [R*12-1:0] ra,
  output logic [R*16-1:0] rd
);
  for (genvar c = 0; c < COPIES; c++) begin : g_c
    if (PORTS == 1) begin : g_sdp
      crl_sdp #(.W(16), .D(4096)) u_m (.clk, .we, .wa, .wd, .re(1'b1), .ra(ra[c*12 +: 12]), .rd(rd[c*16 +: 16]));
    end else begin : g_tdp
      logic [15:0] mem [4096];
      always_ff @(posedge clk) begin
        if (we) mem[wa] <= wd;
        else rd[c*32 +: 16] <= mem[ra[c*24 +: 12]];
      end
      always_ff @(posedge clk) rd[c*32+16 +: 16] <= mem[ra[c*24+12 +: 12]];
    end
  end
endmodule
