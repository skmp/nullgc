// crl_tex_filt_tlut: the palette RAM, 4096 entries x 16 bits (CACHES.md 7), COPIES copies of PORTS read ports each
// (registered reads, a read a port a clock; every write goes to every copy). PORTS 1: crl_sdp, an M10K a 512 x 16 of
// a copy (8 a copy). PORTS 2: true dual port, the write takes port A's clock (TLUT loads and sampling never overlap,
// the cp's barrier), written as Quartus' single clock true dual port template (one address a port: A's is the write
// address while we); Quartus should make it one M10K block a 512 x 16 (not checked: no Quartus run), yosys (simple
// dual port M10K only) makes two. The write is registered once, then a copy (two clocks later: the cp's write mux
// and the F2SDRAM ready to the copies' 32 blocks were the 100 MHz fit's critical routes).
module crl_tex_filt_tlut #(
  parameter int COPIES = 4,
  parameter int PORTS  = 1,
  parameter int R = COPIES * PORTS
) (
  input  logic          clk,
  input  logic          we,
  input  logic [11:0]   wa,
  input  logic [15:0]   wd,
  input  logic [R*12-1:0] ra,
  output logic [R*16-1:0] rd
);
  logic        i_e;
  logic [11:0] i_a;
  logic [15:0] i_d;
  always_ff @(posedge clk) begin
    i_e <= we;
    i_a <= wa;
    i_d <= wd;
  end
  genvar gv_c;
  generate
  for (gv_c = 0; gv_c < COPIES; gv_c++) begin : g_c
    (* dont_merge *) logic        w_e;  // a register set a copy (quartus merged the copies' : -0.4 ns at 100 MHz)
    (* dont_merge *) logic [11:0] w_a;
    (* dont_merge *) logic [15:0] w_d;
    always_ff @(posedge clk) begin
      w_e <= i_e;
      w_a <= i_a;
      w_d <= i_d;
    end
    if (PORTS == 1) begin : g_sdp
      crl_sdp #(.W(16), .D(4096)) u_m (
        .clk, .we(w_e), .wa(w_a), .wd(w_d), .re(1'b1), .ra(ra[gv_c*12 +: 12]), .rd(rd[gv_c*16 +: 16])
      );
    end else begin : g_tdp
      logic [15:0] mem [4096];
      logic [11:0] aa;
      assign aa = w_e ? w_a : ra[gv_c*24 +: 12];
      always_ff @(posedge clk) begin
        if (w_e) begin
          mem[aa] <= w_d;
          rd[gv_c*32 +: 16] <= w_d;
        end else rd[gv_c*32 +: 16] <= mem[aa];
      end
      always_ff @(posedge clk) rd[gv_c*32+16 +: 16] <= mem[ra[gv_c*24+12 +: 12]];
    end
  end
  endgenerate
endmodule
