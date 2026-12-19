// crl_isp_raster_mul: the isp start products (docs/fpga/RTL.md 6.1, COMMANDS.md 6.8: 5 dsp blocks), the only products
// of isp_raster. Registered operands (loaded by their enables) and registered results, so Quartus folds both into
// the blocks:
//   e0 , e1 = a0 ox + b0 oy , a1 ox + b1 oy, mod 2^26: mdl_walk_start's (p->dx[k] / 12) ox + (p->dy[k] / 12) oy , two
//             18x18 a sum (a block each)
//   zx , zy = mulw(s, 43, 3 i, 11) as the model: the low 27 bits of s times b (27x27) and the next 16 (18x18), the
//             high product only to 16 bits; summed outside
// a and b fit 18 bits for every setup prim (16 , COMMANDS.md 6.8)
(* multstyle = "dsp" *)
module crl_isp_raster_mul (
  input  logic               clk,
  input  logic               ld0,  // a1 , b0
  input  logic               ld1,  // a0 , b1 , ox , oy
  input  logic               ldz,  // sx , sy , bi , bj
  input  logic signed [17:0] ia0, ia1, ib0, ib1,
  input  logic signed [12:0] iox, ioy,
  input  logic        [42:0] isx, isy,
  input  logic signed [12:0] ibi, ibj,
  output logic        [25:0] e0, e1,
  output logic        [42:0] zxl, zyl,
  output logic        [15:0] zxh, zyh
);
  logic signed [17:0] a0, a1, b0, b1;
  logic signed [12:0] ox, oy, bi, bj;
  logic        [42:0] sx, sy;
  always_ff @(posedge clk) begin
    if (ld0) begin
      a1 <= ia1;
      b0 <= ib0;
    end
    if (ld1) begin
      a0 <= ia0;
      b1 <= ib1;
      ox <= iox;
      oy <= ioy;
    end
    if (ldz) begin
      sx <= isx;
      sy <= isy;
      bi <= ibi;
      bj <= ibj;
    end
  end

  logic signed [30:0] p0, p1, p2, p3;
  logic signed [40:0] pxl, pyl;
  logic signed [28:0] pxh, pyh;
  assign p0  = a0 * ox;
  assign p1  = b0 * oy;
  assign p2  = a1 * ox;
  assign p3  = b1 * oy;
  assign pxl = $signed({1'b0, sx[26:0]}) * bi;
  assign pyl = $signed({1'b0, sy[26:0]}) * bj;
  assign pxh = $signed({1'b0, sx[42:27]}) * bi;
  assign pyh = $signed({1'b0, sy[42:27]}) * bj;
  always_ff @(posedge clk) begin
    e0  <= 26'(p0 + p1);
    e1  <= 26'(p2 + p3);
    zxl <= 43'(pxl);
    zyl <= 43'(pyl);
    zxh <= pxh[15:0];
    zyh <= pyh[15:0];
  end
endmodule
