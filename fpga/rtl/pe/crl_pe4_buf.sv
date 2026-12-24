// crl_pe4_buf: the pe's two ping-pong tile buffers (docs/fpga/RTL.md 4.5, 4.9, 6.8), colour and z of a 32x32 tile
// each, and the muxes of their ports. Buffer rb is the render buffer (the pe's read-modify-write), the other one the
// load / store buffer (tb_*: a 16-byte beat, 4 pixels of a row, a clock; the plane clears); the z port reads and
// writes buffer zb (isp_hsr's tile, which may be either).
//   colour  4 banks of 256 x 24 by (x + 2 (y & 1)) & 3 at y * 8 + (x >> 2): a quad and a beat are a word of every bank
//   z       8 banks of 128 x 24 by (x & 3) + 4 (y & 1) at (y >> 1) * 8 + (x >> 2): a 4x2 block is a word of every
//           bank, a quad or a beat 4 of them
// Every bank is a crl_sdp (one M10K: 256 x 40 or 128 x 40 used as 24 bits), registered read. Ports are in bank order.
// A buffer's users do not overlap (RTL.md 4.5): the pe first, then the z port, then tb or the clear; the z port may
// use the other buffer while the pe renders (isp_hsr a tile ahead). zr_d comes ZR_LAT 1 clock after zr_re.
// tb_rd comes TB_LAT = 2 clocks after tb_re (the bank read, then the lane rotation and the buffer / plane mux).
// After polly2-rtl polly2-core/rtl/buffers/color_tile_buffer.sv (one owner a port, registered reads).
module crl_pe4_buf (
  input  logic              clk,
  input  logic              rb,       // the render buffer
  // the pe: colour (render buffer), bank order
  input  logic              pc_re,
  input  logic [3:0][7:0]   pc_ra,
  output logic [3:0][23:0]  pc_rd,
  input  logic [3:0]        pc_we,
  input  logic [3:0][7:0]   pc_wa,
  input  logic [3:0][23:0]  pc_wd,
  // the pe: z (render buffer), one block address
  input  logic              pz_re,
  input  logic [6:0]        pz_ra,
  output logic [7:0][23:0]  pz_rd,
  input  logic [7:0]        pz_we,
  input  logic [6:0]        pz_wa,
  input  logic [7:0][23:0]  pz_wd,
  // the z port (isp_hsr), buffer zb
  input  logic              zb,
  input  logic              zr_re,
  input  logic [6:0]        zr_a,
  output logic [7:0][23:0]  zr_d,
  input  logic [7:0]        zw_m,
  input  logic [6:0]        zw_a,
  input  logic [7:0][23:0]  zw_d,
  // the other buffer: a beat (row y = tb_a >> 3, pixels 4 (tb_a & 7) .. + 3), colour or z
  input  logic              tb_re,
  input  logic              tb_we,
  input  logic              tb_z,
  input  logic [7:0]        tb_a,
  input  logic [127:0]      tb_wd,
  output logic [127:0]      tb_rd,
  // the other buffer: plane clears, a word of every bank a clock (z: cl_a < 128)
  input  logic              cl_c,
  input  logic              cl_z,
  input  logic [7:0]        cl_a,
  input  logic [23:0]       cl_cv,
  input  logic [23:0]       cl_zv
);
  logic ty;
  assign ty = tb_a[3];

  // the other buffer's write bus: the clear, else the beat (colour bank k holds pixel k ^ 2 (y & 1), z bank k pixel
  // k & 3 of row y, k >> 2 == y & 1)
  logic             oc_we;
  logic [7:0]       oc_a;
  logic [3:0][23:0] oc_d;
  logic [7:0]       oz_we;
  logic [6:0]       oz_a;
  logic [7:0][23:0] oz_d;
  always_comb begin
    oc_we = cl_c || (tb_we && !tb_z);
    oc_a  = cl_c ? cl_a : tb_a;
    for (int k = 0; k < 4; k++) oc_d[k] = cl_c ? cl_cv : tb_wd[32 * (k ^ (32'(ty) << 1)) +: 24];
    oz_a = cl_z ? cl_a[6:0] : {tb_a[7:4], tb_a[2:0]};
    for (int k = 0; k < 8; k++) begin
      oz_we[k] = cl_z ? !cl_a[7] : tb_we && tb_z && ty == 1'(k >> 2);
      oz_d[k]  = cl_z ? cl_zv : tb_wd[32 * (k & 3) +: 24];
    end
  end

  logic [1:0][3:0][23:0] crd;
  logic [1:0][7:0][23:0] zrd;
  genvar gv_b, gv_k;
  generate
  for (gv_b = 0; gv_b < 2; gv_b++) begin : g_buf
    logic ren, zpt, pr, zr;
    assign ren = rb == 1'(gv_b);
    assign zpt = zb == 1'(gv_b);
    assign pr  = ren && pz_re;
    assign zr  = zpt && zr_re;
    for (gv_k = 0; gv_k < 4; gv_k++) begin : g_c
      crl_sdp #(.W(24), .D(256)) u_ram (
        .clk(clk), .we(ren ? pc_we[gv_k] : oc_we), .wa(ren ? pc_wa[gv_k] : oc_a), .wd(ren ? pc_wd[gv_k] : oc_d[gv_k]),
        .re(ren ? pc_re : tb_re && !tb_z), .ra(ren ? pc_ra[gv_k] : tb_a), .rd(crd[gv_b][gv_k])
      );
    end
    for (gv_k = 0; gv_k < 8; gv_k++) begin : g_z
      logic        pw, zw, we;
      logic [6:0]  wa;
      logic [23:0] wd;
      always_comb begin
        pw = ren && pz_we[gv_k];
        zw = zpt && zw_m[gv_k];
        we = pw || zw || (!ren && oz_we[gv_k]);
        wa = pw ? pz_wa : zw ? zw_a : oz_a;
        wd = pw ? pz_wd[gv_k] : zw ? zw_d[gv_k] : oz_d[gv_k];
      end
      crl_sdp #(.W(24), .D(128)) u_ram (
        .clk(clk), .we(we), .wa(wa), .wd(wd), .re(pr || zr || (!ren && tb_re && tb_z)),
        .ra(pr ? pz_ra : zr ? zr_a : {tb_a[7:4], tb_a[2:0]}), .rd(zrd[gv_b][gv_k])
      );
    end
  end
  endgenerate

  // read data: the render buffer to the pe, buffer zb to the z port, the other buffer to tb (in pixel order)
  logic rb1, zb1, tz1, ty1;
  always_ff @(posedge clk) begin
    rb1 <= rb;
    zb1 <= zb;
    tz1 <= tb_z;
    ty1 <= ty;
  end
  assign pc_rd = crd[rb1];
  assign pz_rd = zrd[rb1];
  assign zr_d  = zrd[zb1];

  always_ff @(posedge clk)
    for (int j = 0; j < 4; j++)
      tb_rd[32 * j +: 32] <= {8'd0, tz1 ? zrd[!rb1][j + 4 * 32'(ty1)] : crd[!rb1][j ^ (32'(ty1) << 1)]};
endmodule
