// crl_tsp_att_quad: tsp_att's quad path, z, the fog z and the colours of a quad (mdl_att_quad: pl_quad, pl_px,
// gx_z_clamp, gx_fz_set, gx_c_clamp) from the started planes of its context, a quad a clock. Per plane the quad's value
// is v + qx dx + r dy mod 2^w: four terms by the bits of qx and r, each 0, dx, dy or dx + dy (stored), summed by
// 2-input adders over 3 stages (43 bits for z, 27 for colours); then the 4 pixels add their offsets (bits 45-14 / 29-14
// only: an offset's low 14 bits are 0, and the low 3 bits of a plane never reach an output) and are clamped. The
// stores: per context the z plane and NCOL lanes of colour planes (a lane holds channels c with c % NCOL == lane), each
// split as the start unit writes it: v, the steps {dxy, dy, dx} (both read when a quad enters) and the offsets (read 3
// clocks later), MLAB sized (CTX x 2 / NCOL deep), read combinationally where they are used. With NCOL 1 a prim with 2
// colours takes 2 entries a quad (pass 0 channel 0, pass 1 channel 1), merged at the output.
// Entries come from the issue through a FIFO (e_full is its back pressure); the pipe moves when the output register is
// free or taken (q_rdy), so a stall holds every stage. Latency: 6 clocks from the FIFO to q_v.
module crl_tsp_att_quad #(
  parameter  int NCOL = 1,
  parameter  int CTX  = 8,
  parameter  int LG_E = 3,
  localparam int CW   = $clog2(CTX),
  localparam int CHD  = 2 / NCOL,
  localparam int CA   = CW + (CHD == 2 ? 1 : 0),
  localparam int EW   = 5 + 1 + 1 + 4 + 4 + 4 + 4 + 4 + 3 + 6 + 2 + 9 + 2
) (
  input  logic          clk,
  input  logic          rst,
  // entries: {ctx 5, pass, fin, qx, r, m, fm, sm, {pez, eot, lastp}, prim, slot, tile, ncol}
  input  logic          e_push,
  input  logic [EW-1:0] e_d,
  output logic          e_full,
  // plane writes from the start unit
  input  logic          ew_v,
  input  logic          ow_v,
  input  logic          vw_v,
  input  logic [3:0]    ew_p,
  input  logic [3:0]    ow_p,
  input  logic [3:0]    vw_p,
  input  logic [CW-1:0] zw_ctx,
  input  logic [128:0]  ew_d,
  input  logic [127:0]  ow_d,
  input  logic [42:0]   vw_d,
  // the quad stream (RTL.md 4.6)
  output logic          q_v,
  input  logic          q_rdy,
  output logic [5:0]    q_prim,
  output logic [1:0]    q_slot,
  output logic [3:0]    q_qx,
  output logic [3:0]    q_r,
  output logic [8:0]    q_tile,
  output logic [3:0]    q_m,
  output logic [3:0]    q_fm,
  output logic [3:0]    q_sm,
  output logic          q_pez,
  output logic          q_eot,
  output logic          q_lastp,
  output logic [95:0]   q_z,
  output logic [143:0]  q_zf,
  output logic [255:0]  q_clr,
  // an entry's last store read (its offsets): the context it read
  output logic          u_v,
  output logic [CW-1:0] u_ctx
);
  import crl_tsp_att_pkg::*;

  typedef struct packed {
    logic [4:0] ctx;
    logic       pass;
    logic       fin;
    logic [3:0] qx;
    logic [3:0] r;
    logic [3:0] m;
    logic [3:0] fm;
    logic [3:0] sm;
    logic [2:0] fl;
    logic [5:0] prim;
    logic [1:0] slot;
    logic [8:0] tile;
    logic [1:0] ncol;
  } ent_t;

  localparam int NL = NCOL * 4;

  logic ef_v, ef_pop, adv;
  ent_t ef_q;

  crl_fifo #(.W(EW), .LG(LG_E)) ef (
    .clk, .rst, .push(e_push), .d(e_d), .full(e_full), .pop(ef_pop), .v(ef_v), .q(ef_q)
  );
  assign adv    = !q_v || q_rdy;
  assign ef_pop = adv;

  // ------------------------------------------------------------------------------------------------ stores
  function automatic logic [CA-1:0] caddr(input logic [CW-1:0] c, input logic ch);
    if (CHD == 2) return CA'({c, ch});
    return CA'(c);
  endfunction

  logic [42:0]  zv_m [CTX];
  logic [128:0] ze_m [CTX];
  logic [127:0] zo_m [CTX];
  logic [26:0]  cv_m [NL][CTX * CHD];
  logic [80:0]  ce_m [NL][CTX * CHD];
  logic [63:0]  co_m [NL][CTX * CHD];
  logic [171:0] ze;
  logic [127:0] zx;
  logic [107:0] ce [NL];
  logic [63:0]  cx [NL];

  ent_t a_e, b_e, c_e, d_e, e_e;
  logic a_v, b_v, c_v, d_v, e_v;

  // a colour write: plane 1 + 4 c + k -> lane (c % NCOL) * 4 + k, address {ctx, c / NCOL}
  function automatic logic [2:0] wlane(input logic [3:0] p);
    logic [3:0] q;
    q = p - 4'd1;
    return NCOL == 2 ? q[2:0] : {1'b0, q[1:0]};
  endfunction
  function automatic logic [CA-1:0] waddr(input logic [CW-1:0] c, input logic [3:0] p);
    logic [3:0] q;
    q = p - 4'd1;
    return caddr(c, NCOL == 2 ? 1'b0 : q[2]);
  endfunction

  logic [CA-1:0] ra, rx, wav, wae, wao;
  logic [2:0]    wlv, wle, wlo;
  assign wav = waddr(zw_ctx, vw_p);
  assign wae = waddr(zw_ctx, ew_p);
  assign wao = waddr(zw_ctx, ow_p);
  assign wlv = wlane(vw_p);
  assign wle = wlane(ew_p);
  assign wlo = wlane(ow_p);
  assign ra    = caddr(a_e.ctx[CW-1:0], a_e.pass);
  assign rx    = caddr(d_e.ctx[CW-1:0], d_e.pass);
  assign u_v   = adv && d_v;
  assign u_ctx = d_e.ctx[CW-1:0];

  always_ff @(posedge clk) begin
    if (vw_v && vw_p == 4'd0) zv_m[zw_ctx] <= vw_d;
    if (ew_v && ew_p == 4'd0) ze_m[zw_ctx] <= ew_d;
    if (ow_v && ow_p == 4'd0) zo_m[zw_ctx] <= ow_d;
    for (int l = 0; l < NL; l++) begin
      if (vw_v && vw_p != 4'd0 && 32'(wlv) == l) cv_m[l][wav] <= vw_d[26:0];
      if (ew_v && ew_p != 4'd0 && 32'(wle) == l) ce_m[l][wae] <= {ew_d[112:86], ew_d[69:43], ew_d[26:0]};
      if (ow_v && ow_p != 4'd0 && 32'(wlo) == l) co_m[l][wao] <= {ow_d[111:96], ow_d[79:64], ow_d[47:32], ow_d[15:0]};
    end
  end

  // read as the entry gets there (MLAB reads): the eval words at a, the offsets at d
  always_comb begin
    ze = {ze_m[a_e.ctx[CW-1:0]], zv_m[a_e.ctx[CW-1:0]]};
    for (int l = 0; l < NL; l++) ce[l] = {ce_m[l][ra], cv_m[l][ra]};
    zx = zo_m[d_e.ctx[CW-1:0]];
    for (int l = 0; l < NL; l++) cx[l] = co_m[l][rx];
  end

  // ------------------------------------------------------------------------------------------------ v + qx dx + r dy
  function automatic logic [42:0] sel(input logic x, input logic y, input logic [42:0] dx, input logic [42:0] dy,
                                      input logic [42:0] dxy);
    return x ? (y ? dxy : dx) : (y ? dy : 43'd0);
  endfunction

  // [0] z, [1 + l] colour lane l (27 bits used)
  logic [42:0] pv [NL+1], pdx [NL+1], pdy [NL+1], pdxy [NL+1];
  logic [42:0] t0 [NL+1], t1 [NL+1], t2 [NL+1], u0 [NL+1], u1 [NL+1], vq [NL+1];

  always_comb begin
    {pdxy[0], pdy[0], pdx[0], pv[0]} = ze;
    for (int l = 0; l < NL; l++) begin
      pv[l+1]   = {16'd0, ce[l][26:0]};
      pdx[l+1]  = {16'd0, ce[l][53:27]};
      pdy[l+1]  = {16'd0, ce[l][80:54]};
      pdxy[l+1] = {16'd0, ce[l][107:81]};
    end
  end

  always_ff @(posedge clk) begin
    if (adv) begin
      for (int p = 0; p <= NL; p++) begin
        t0[p] <= pv[p] + sel(a_e.qx[0], a_e.r[0], pdx[p], pdy[p], pdxy[p]);
        t1[p] <= (sel(a_e.qx[1], a_e.r[1], pdx[p], pdy[p], pdxy[p]) << 1) +
                 (sel(a_e.qx[2], a_e.r[2], pdx[p], pdy[p], pdxy[p]) << 2);
        t2[p] <= sel(a_e.qx[3], a_e.r[3], pdx[p], pdy[p], pdxy[p]) << 3;
        u0[p] <= t0[p] + t1[p];
        u1[p] <= t2[p];
        vq[p] <= u0[p] + u1[p];
      end
    end
  end

  // ------------------------------------------------------------------------------------------------ pixels
  // z: bits 45-14 of v << 3 + o_i, + 1 at bit 14 for the fog's (+ 0x4000); colour: bits 29-14
  logic [31:0] zs [4], fs [6];
  logic [15:0] cs [NL][4];

  always_ff @(posedge clk) begin
    if (adv) begin
      for (int i = 0; i < 4; i++) begin
        zs[i] <= vq[0][42:11] + zx[i*32 +: 32];
        fs[i] <= vq[0][42:11] + zx[i*32 +: 32] + 32'd1;
      end
      fs[4] <= vq[0][42:11] + 32'd1;
      fs[5] <= vq[0][42:11];
      for (int l = 0; l < NL; l++)
        for (int i = 0; i < 4; i++) cs[l][i] <= vq[l+1][26:11] + cx[l][i*16 +: 16];
    end
  end

  // ------------------------------------------------------------------------------------------------ valid, out
  always_ff @(posedge clk) begin
    if (rst) {a_v, b_v, c_v, d_v, e_v} <= '0;
    else if (adv) {a_v, b_v, c_v, d_v, e_v} <= {ef_v, a_v, b_v, c_v, d_v};
    if (adv) {a_e, b_e, c_e, d_e, e_e} <= {ef_q, a_e, b_e, c_e, d_e};
  end

  // the clamped colours of this entry: [lane][pixel][component]
  logic [7:0]  cc [NL][4];
  logic [255:0] clr;
  always_comb begin
    for (int l = 0; l < NL; l++)
      for (int i = 0; i < 4; i++) cc[l][i] = cclamp(cs[l][i][15:1]);
    clr = '0;
    for (int c = 0; c < 2; c++)
      for (int i = 0; i < 4; i++)
        for (int k = 0; k < 4; k++) begin
          clr[((c * 4 + i) * 4 + k) * 8 +: 8] = NCOL == 2 ? cc[c*4+k][i] : cc[k][i];
          // the channels the prim doesn't have are 0
          if (2'(c) >= e_e.ncol) clr[((c * 4 + i) * 4 + k) * 8 +: 8] = 8'd0;
        end
  end

  always_ff @(posedge clk) begin
    if (rst) q_v <= 1'b0;
    else if (adv) q_v <= e_v && e_e.fin;
    if (adv) begin
      q_prim  <= e_e.prim;
      q_slot  <= e_e.slot;
      q_qx    <= e_e.qx;
      q_r     <= e_e.r;
      q_tile  <= e_e.tile;
      q_m     <= e_e.m;
      q_fm    <= e_e.fm;
      q_sm    <= e_e.sm;
      {q_pez, q_eot, q_lastp} <= e_e.fl;
      for (int i = 0; i < 4; i++) q_z[i*24 +: 24] <= zclamp(zs[i][31:1]);
      for (int i = 0; i < 6; i++) q_zf[i*24 +: 24] <= zclamp(fs[i][31:1]);
    end
    // colour 0 from pass 0, colour 1 from the last pass (NCOL 1: a 2 colour prim's pass 0 entry leaves colour 0 in
    // q_clr for its pass 1, w/o q_v)
    if (adv && e_v && (NCOL == 2 || !e_e.pass)) q_clr[127:0] <= clr[127:0];
    if (adv && e_v && (NCOL == 2 || e_e.fin)) q_clr[255:128] <= clr[255:128];
  end
endmodule
