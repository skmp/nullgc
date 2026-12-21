// crl_tex_filt_tlut: the palette RAM, 4096 entries x 16 bits (CACHES.md 7), COPIES copies of PORTS read ports each
// (registered reads, a read a port a clock; every write goes to every copy). PORTS 1: crl_sdp, an M10K a 512 x 16 of
// a copy (8 a copy). PORTS 2: true dual port, the write takes port A's clock (TLUT loads and sampling never overlap,
// the cp's barrier), written as Quartus' single clock true dual port template (one address a port: A's is the write
// address while we); Quartus should make it one M10K block a 512 x 16 (not checked: no Quartus run), yosys (simple
// dual port M10K only) makes two. The write is registered a copy (a clock later: the cp's write mux to the copies'
// 32 blocks was a critical route).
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
    (* dont_merge *) logic        w_e;  // a register set a copy (quartus merged the copies' : -0.4 ns at 100 MHz)
    (* dont_merge *) logic [11:0] w_a;
    (* dont_merge *) logic [15:0] w_d;
    always_ff @(posedge clk) begin
      w_e <= we;
      w_a <= wa;
      w_d <= wd;
    end
    if (PORTS == 1) begin : g_sdp
      crl_sdp #(.W(16), .D(4096)) u_m (
        .clk, .we(w_e), .wa(w_a), .wd(w_d), .re(1'b1), .ra(ra[c*12 +: 12]), .rd(rd[c*16 +: 16])
      );
    end else begin : g_tdp
      logic [15:0] mem [4096];
      logic [11:0] aa;
      assign aa = w_e ? w_a : ra[c*24 +: 12];
      always_ff @(posedge clk) begin
        if (w_e) begin
          mem[aa] <= w_d;
          rd[c*32 +: 16] <= w_d;
        end else rd[c*32 +: 16] <= mem[aa];
      end
      always_ff @(posedge clk) rd[c*32+16 +: 16] <= mem[ra[c*24+12 +: 12]];
    end
  end
endmodule
