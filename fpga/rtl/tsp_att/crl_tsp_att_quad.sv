// crl_tsp_att_quad: tsp_att's quad path, z, the fog z and the colours of a quad (mdl_att_quad: pl_quad, pl_px,
// gx_z_clamp, gx_fz_set, gx_c_clamp) from the started planes of its context, a quad a clock. Per plane the quad's value
// is v + qx dx + r dy mod 2^w: four terms by the bits of qx and r, each 0, dx, dy or dx + dy (stored), summed over 2
// stages (43 bits for z, 27 for colours; the second a 3:2 compressor and an adder); then the 4 pixels add their offsets
// (bits 45-14 / 29-14 only: an offset's low 14 bits are 0, and the low 3 bits of a plane never reach an output) and are
// clamped. The stores: per context the z plane and NCOL lanes of colour planes (a lane holds channels c with c % NCOL
// == lane), each split as the start unit writes it: v, the steps {dxy, dy, dx} (both read as an entry leaves the FIFO)
// and the offsets (read two stages before they are added), registered reads w/ the M10K's output register behind them
// (M10K: they are wide and shallow, CTX x 2 / NCOL deep, and the device has M10K to spare where it has no ALMs). With
// NCOL 1 a prim with 2 colours takes 2 entries a quad (pass 0 channel 0, pass 1 channel 1), merged at the output.
// Entries come from the issue through a FIFO (e_full is its back pressure); the pipe moves when the output register is
// free or taken (q_rdy), so a stall holds every stage (and the stores' read registers). Latency: 6 clocks from the
// FIFO to q_v.
module crl_tsp_att_quad #(
  parameter  int NCOL = 1,
  parameter  int CTX  = 8,
  parameter  int LG_E = 3,
  parameter  int TYW  = 5,
  parameter int CW   = $clog2(CTX),
  parameter int CHD  = 2 / NCOL,
  parameter int CA   = CW + (CHD == 2 ? 1 : 0),
  parameter int EW   = 5 + 1 + 1 + 4 + 4 + 4 + 4 + 4 + 3 + 6 + 2 + 5 + TYW + 2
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
  input  logic [CW-1:0] ew_ctx,
  input  logic [CW-1:0] ow_ctx,
  input  logic [CW-1:0] vw_ctx,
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
  output logic [4+TYW:0] q_tile,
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
    logic [4+TYW:0] tile;
    logic [1:0] ncol;
  } ent_t;

  localparam int NL = NCOL * 4;

  logic ef_v, ef_pop, adv, ef_full;
  ent_t ef_q;

  crl_fifo #(.W(EW), .LG(LG_E)) ef (
    .clk, .rst, .push(e_push), .d(e_d), .full(ef_full), .pop(ef_pop), .v(ef_v), .q(ef_q)
  );
  assign adv    = !q_v || q_rdy;
  assign ef_pop = adv;
  // e_full a register: the entries counted (the issue's go has it and hundreds of loads behind)
  logic [LG_E:0] ef_n;
  logic          ef_o;
  assign ef_o = ef_v && adv;
  always_ff @(posedge clk) begin
    if (rst) begin
      ef_n   <= '0;
      e_full <= 1'b0;
    end else begin
      ef_n   <= ef_n + (LG_E + 1)'(e_push) - (LG_E + 1)'(ef_o);
      e_full <= !ef_o && (ef_n[LG_E] || (&ef_n[LG_E-1:0] && e_push));
    end
  end
`ifndef SYNTHESIS
  logic seen;  // a reset was (the registers are random before it)
  initial seen = 1'b0;
  always_ff @(posedge clk)
    if (rst) seen <= 1'b1;
    else if (seen && (e_full != ef_full || (e_push && ef_full))) $error("crl_tsp_att_quad: e_full");
`endif

  // ------------------------------------------------------------------------------------------------ stores
  function automatic logic [CA-1:0] caddr(input logic [CW-1:0] c, input logic ch);
    if (CHD == 2) return CA'({c, ch});
    return CA'(c);
  endfunction

  (* ramstyle = "M10K" *) logic [42:0]  zv_m [CTX];
  (* ramstyle = "M10K" *) logic [128:0] ze_m [CTX];
  (* ramstyle = "M10K" *) logic [127:0] zo_m [CTX];
  // _r: the memory's output, then its output register (a memory's word into an adder was too long)
  logic [42:0]  zv_r, zv;
  logic [128:0] ze_r, ze;
  logic [127:0] zx_r, zx;
  logic [26:0]  cv [NL];
  logic [80:0]  ce [NL];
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
  assign wav = waddr(vw_ctx, vw_p);
  assign wae = waddr(ew_ctx, ew_p);
  assign wao = waddr(ow_ctx, ow_p);
  assign wlv = wlane(vw_p);
  assign wle = wlane(ew_p);
  assign wlo = wlane(ow_p);
  assign ra    = caddr(ef_q.ctx[CW-1:0], ef_q.pass);
  assign rx    = caddr(b_e.ctx[CW-1:0], b_e.pass);
  // the offsets' read is an entry's last
  assign u_v   = adv && b_v;
  assign u_ctx = b_e.ctx[CW-1:0];

  // the eval words read as an entry leaves the FIFO (in zv, ze at b), the offsets at b (in zx at d)
  always_ff @(posedge clk) begin
    if (vw_v && vw_p == 4'd0) zv_m[vw_ctx] <= vw_d;
    if (ew_v && ew_p == 4'd0) ze_m[ew_ctx] <= ew_d;
    if (ow_v && ow_p == 4'd0) zo_m[ow_ctx] <= ow_d;
    if (adv) begin
      zv_r <= zv_m[ef_q.ctx[CW-1:0]];
      ze_r <= ze_m[ef_q.ctx[CW-1:0]];
      zx_r <= zo_m[b_e.ctx[CW-1:0]];
      zv   <= zv_r;
      ze   <= ze_r;
      zx   <= zx_r;
    end
  end
  genvar gv_l;
  generate
  for (gv_l = 0; gv_l < NL; gv_l++) begin : g_cs
    (* ramstyle = "M10K" *) logic [26:0] cv_m [CTX * CHD];
    (* ramstyle = "M10K" *) logic [80:0] ce_m [CTX * CHD];
    (* ramstyle = "M10K" *) logic [63:0] co_m [CTX * CHD];
    logic [26:0] cv_r;
    logic [80:0] ce_r;
    logic [63:0] cx_r;
    always_ff @(posedge clk) begin
      if (vw_v && vw_p != 4'd0 && 32'(wlv) == gv_l) cv_m[wav] <= vw_d[26:0];
      if (ew_v && ew_p != 4'd0 && 32'(wle) == gv_l) ce_m[wae] <= {ew_d[112:86], ew_d[69:43], ew_d[26:0]};
      if (ow_v && ow_p != 4'd0 && 32'(wlo) == gv_l) co_m[wao] <= {ow_d[111:96], ow_d[79:64], ow_d[47:32], ow_d[15:0]};
      if (adv) begin
        cv_r     <= cv_m[ra];
        ce_r     <= ce_m[ra];
        cx_r     <= co_m[rx];
        cv[gv_l] <= cv_r;
        ce[gv_l] <= ce_r;
        cx[gv_l] <= cx_r;
      end
    end
  end
  endgenerate

  // ------------------------------------------------------------------------------------------------ v + qx dx + r dy
  function automatic logic [42:0] sel(input logic x, input logic y, input logic [42:0] dx, input logic [42:0] dy,
                                      input logic [42:0] dxy);
    return x ? (y ? dxy : dx) : (y ? dy : 43'd0);
  endfunction

  // [0] z, [1 + l] colour lane l (27 bits used)
  logic [42:0] pv [NL+1], pdx [NL+1], pdy [NL+1], pdxy [NL+1];
  logic [42:0] t0 [NL+1], t1 [NL+1], t2 [NL+1], vq [NL+1];

  always_comb begin
    pv[0] = zv;
    {pdxy[0], pdy[0], pdx[0]} = ze;
    for (int l = 0; l < NL; l++) begin
      pv[l+1]   = {16'd0, cv[l]};
      pdx[l+1]  = {16'd0, ce[l][26:0]};
      pdy[l+1]  = {16'd0, ce[l][53:27]};
      pdxy[l+1] = {16'd0, ce[l][80:54]};
    end
  end

  // c: v + term 0, terms 1 + 2, term 3; d: their sum
  always_ff @(posedge clk) begin
    if (adv) begin
      for (int p = 0; p <= NL; p++) begin
        t0[p] <= pv[p] + sel(b_e.qx[0], b_e.r[0], pdx[p], pdy[p], pdxy[p]);
        t1[p] <= (sel(b_e.qx[1], b_e.r[1], pdx[p], pdy[p], pdxy[p]) << 1) +
                 (sel(b_e.qx[2], b_e.r[2], pdx[p], pdy[p], pdxy[p]) << 2);
        t2[p] <= sel(b_e.qx[3], b_e.r[3], pdx[p], pdy[p], pdxy[p]) << 3;
        vq[p] <= 43'(add3({1'b0, t0[p]}, {1'b0, t1[p]}, {1'b0, t2[p]}));
      end
    end
  end

  // ------------------------------------------------------------------------------------------------ pixels
  // e: z: bits 45-14 of v << 3 + o_i, + 1 at bit 14 for the fog's (+ 0x4000; the adder's carry in, not a second
  // adder); colour: bits 29-14
  logic [31:0] zs [4], fs [6];
  logic [15:0] cs [NL][4];

  always_ff @(posedge clk) begin
    if (adv) begin
      for (int i = 0; i < 4; i++) begin
        zs[i] <= vq[0][42:11] + zx[i*32 +: 32];
        fs[i] <= 32'(({vq[0][42:11], 1'b1} + {zx[i*32 +: 32], 1'b1}) >> 1);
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
`ifndef SYNTHESIS
  // the fog's z is the z + 1
  always_ff @(posedge clk)
    if (seen && e_v)
      for (int i = 0; i < 4; i++)
        if (fs[i] != zs[i] + 32'd1) $error("crl_tsp_att_quad: the fog's z");
`endif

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
