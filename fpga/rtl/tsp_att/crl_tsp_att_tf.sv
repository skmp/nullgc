// crl_tsp_att_tf: a texcoord front of tsp_att, the 4 pixels of a quad for one started texcoord plane a clock
// (mdl_att_quad's pl_quad and pl_px w/ a covered pixel c0; mdl_pl.cpp). Its bank of the plane store holds, per
// {context, texcoord, plane}, what the start unit made (crl_tsp_att_start): the steps dx, dy, dx + dy (the low 44 bits
// of 3 sx, 3 sy, 3 (sx + sy)), the offsets X, Y, X + Y (bits 57-12 of the same: pl_ofs_t's 12 sx, 12 sy, their sum,
// bits 59-14) and v (44 bits). Per plane, a name ends in the clock it is seen in (the read at r):
//   a  the steps and v (read at r); b = v + qx dx + r dy mod 2^44 as the quad path's four terms (0, dx, dy, dx + dy by
//      the bits of qx and r): b t0 t1 t2, c their sum; the offsets read at b
//   d  B = b' >> 14 (b' = b << 3, 47 bits; the 3 low bits of a plane and the offsets' 14 never reach bit 14), and for
//      oc = o[c0]: P = sx47(b' + oc) is b' + oc - 2^47 M, M = (oc >> 47) + the carry into bit 47 + bit 46 of the sum,
//      so pixel i = P + o[i] - oc = b' + o[i] - 2^47 M (pl_px w/ c0, mod 2^60): B + O_i (O_i = o[i] >> 14) and M at d,
//      bits 59-14 of the pixels out of d (o_px, the 13 high bits less M, logic after d's registers)
// Fixed latency, no stalls: a plane read at r is out at d (4 clocks), its tag w/ it. The store's words are M10K:
// wide and shallow, written by the start unit while no task reads them (the context isn't ready).
(* multstyle = "logic" *)
module crl_tsp_att_tf #(
  parameter  int AW  = 6,
  parameter  int TGW = 8
) (
  input  logic           clk,
  input  logic           rst,
  // plane writes: the steps / offsets {3 (sx + sy), 3 sy, 3 sx} mod 2^58, v
  input  logic           tw_v,
  input  logic [AW-1:0]  tw_a,
  input  logic [173:0]   tw_d,
  input  logic           tv_v,
  input  logic [AW-1:0]  tv_a,
  input  logic [43:0]    tv_d,
  // a plane: its address, the quad, the covered pixel c0 (a clock later, at a)
  input  logic           r_v,
  input  logic [AW-1:0]  r_a,
  input  logic [3:0]     r_qx,
  input  logic [3:0]     r_r,
  input  logic [1:0]     a_c0,
  input  logic [TGW-1:0] r_tag,
  // the plane's 4 pixels, bits 59-14
  output logic           o_v,
  output logic [TGW-1:0] o_tag,
  output logic [183:0]   o_px
);
  import crl_tsp_att_pkg::*;

  localparam int D = 1 << AW;

  (* ramstyle = "M10K" *) logic [131:0] me [D];
  (* ramstyle = "M10K" *) logic [137:0] mo [D];
  (* ramstyle = "M10K" *) logic [43:0]  mv [D];
  always_ff @(posedge clk) begin
    if (tw_v) begin
      me[tw_a] <= {tw_d[159:116], tw_d[101:58], tw_d[43:0]};
      mo[tw_a] <= {tw_d[173:128], tw_d[115:70], tw_d[57:12]};
    end
    if (tv_v) mv[tv_a] <= tv_d;
  end

  typedef struct packed {
    logic           v;
    logic [3:0]     qx;
    logic [3:0]     r;
    logic [AW-1:0]  a;
    logic [TGW-1:0] tag;
  } tg_t;
  tg_t        ta, tb, tc, td;
  logic [1:0] cb, cc;

  // a
  logic [131:0] e;
  logic [43:0]  v;
  always_ff @(posedge clk) begin
    if (r_v) begin
      e <= me[r_a];
      v <= mv[r_a];
    end
    if (rst) ta.v <= 1'b0;
    else ta.v <= r_v;
    {ta.qx, ta.r, ta.a, ta.tag} <= {r_qx, r_r, r_a, r_tag};
    if (rst) {tb.v, tc.v, td.v} <= '0;
    else {tb.v, tc.v, td.v} <= {ta.v, tb.v, tc.v};
    {tb[$bits(tg_t)-2:0], tc[$bits(tg_t)-2:0], td[$bits(tg_t)-2:0]} <=
      {ta[$bits(tg_t)-2:0], tb[$bits(tg_t)-2:0], tc[$bits(tg_t)-2:0]};
    {cb, cc} <= {a_c0, cb};
  end

  // b, c: v + qx dx + r dy
  function automatic logic [43:0] sel(input logic x, input logic y, input logic [131:0] s);
    return x ? (y ? s[131:88] : s[43:0]) : (y ? s[87:44] : 44'd0);
  endfunction

  logic [43:0]  t0, t1, t2, bq;
  logic [137:0] o;
  always_ff @(posedge clk) begin
    t0 <= v + sel(ta.qx[0], ta.r[0], e);
    t1 <= (sel(ta.qx[1], ta.r[1], e) << 1) + (sel(ta.qx[2], ta.r[2], e) << 2);
    t2 <= sel(ta.qx[3], ta.r[3], e) << 3;
    if (tb.v) o <= mo[tb.a];
    bq <= add3(t0, t1, t2);
  end

  // d: B + O_i, M
  logic [45:0] oc;
  logic [33:0] sm;
  logic [45:0] p1, p2, p3;
  logic [32:0] bd;
  logic [12:0] md;
  always_comb begin
    case (cc)
      2'd0: oc = 46'd0;
      2'd1: oc = o[45:0];
      2'd2: oc = o[91:46];
      default: oc = o[137:92];
    endcase
    sm = {1'b0, bq[43:11]} + {1'b0, oc[32:0]};
  end
  always_ff @(posedge clk) begin
    bd <= bq[43:11];
    p1 <= {13'd0, bq[43:11]} + o[45:0];
    p2 <= {13'd0, bq[43:11]} + o[91:46];
    p3 <= {13'd0, bq[43:11]} + o[137:92];
    md <= oc[45:33] + 13'(sm[33]) + 13'(sm[32]);
  end

  assign o_v   = td.v;
  assign o_tag = td.tag;
  assign o_px  = {p3[45:33] - md, p3[32:0], p2[45:33] - md, p2[32:0], p1[45:33] - md, p1[32:0], 13'd0 - md, bd};
endmodule
