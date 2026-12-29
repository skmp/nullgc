// crl_dsp_alu: ax, ac, the product, their flags (dsp_exec.cpp exec_alu). R: rn, operand b, the multiplier's operands and the
// shift count are made; loads and moves to ax are written. E: one addition of up to 3 numbers (x, y, the last product:
// the product is kept as pb + pm, so that madd, addp and the rest don't wait for its sum), logic, the shifter; ac and w,
// the 16 bits of a store or a move. The flags are a clock later (W). r_go: R's instruction leaves it. e_v: one is in E.
module crl_dsp_alu
  import crl_dsp_pkg::*;
(
  input  logic        clk,
  input  logic        rst,
  input  logic        r_go,
  input  uop_t        r,
  input  logic [15:0] r_a,     // the A stage's value
  input  logic [15:0] m1,
  input  logic [15:0] m2,
  input  logic        e_v,
  input  uop_t        e,
  output logic [15:0] w,
  output logic [15:0] wq,      // the last w
  output logic [15:0] rn,      // R's 16 bits
  // D, while nothing is in the pipeline
  input  logic        sr_we,
  input  logic [15:0] sr_d,
  output logic [15:0] sr,
  input  logic [1:0]  p_sel,
  output logic [15:0] p_q      // prod.l .m1 .h .m2
);
  logic [39:0] ac [2] /*verilator public_flat_rw*/;
  logic [15:0] ax [4] /*verilator public_flat_rw*/;  // ax0.l ax1.l ax0.h ax1.h
  logic [39:0] pb /*verilator public_flat_rw*/;
  logic [35:0] pm /*verilator public_flat_rw*/;
  typedef enum logic [1:0] { P_SUM, P_MUL, P_RAW } pf_t;
  logic [1:0]  pf /*verilator public_flat_rw*/;      // what the four registers read as
  logic        pmn /*verilator public_flat_rw*/;     // - pm
  logic [15:0] srq /*verilator public_flat_rw*/;
  logic        am, sxm, su;
  assign sr  = srq;
  assign am  = srq[13];
  assign sxm = srq[14];
  assign su  = srq[15];

  // the product
  logic [39:0] pmx, pr, pv;
  logic        pco, pnn;
  assign pmx       = {{4{pm[35]}}, pm} ^ {40{pmn}};
  assign {pco, pr} = {1'b0, pb} + {1'b0, pmx} + 41'(pmn);
  assign pnn       = pr[39:32] == 8'd0 && pr[31:20] != 12'hFFF;  // as set_mul's
  logic [15:0] pv2;
  assign pv2 = pf == P_RAW ? pm[31:16] : pf == P_MUL && pnn ? {pr[31:20] + 12'd1, pr[19:16]} : 16'h0;
  assign pv  = pf == P_RAW ? pb : pf == P_MUL && pnn ? {24'hFFFFF0, pr[15:0]} : pr;
  always_comb
    unique case (p_sel)
      2'd0: p_q = pv[15:0];
      2'd1: p_q = pv[31:16];
      2'd2: p_q = {8'h0, pv[39:32]};
      2'd3: p_q = pv2;
    endcase

  // an accumulator's part as moves and stores read it
  function automatic logic [15:0] acp(input logic [4:0] n, input logic [39:0] c, input logic sat);
    if (!n[3]) return {{8{c[39]}}, c[39:32]};
    if (!n[1]) return c[15:0];
    return sat && c[39:31] != 9'h000 && c[39:31] != 9'h1FF ? {c[39], {15{!c[39]}}} : c[31:16];
  endfunction

  // R
  logic [15:0] bx;
  logic [39:0] rb, eb;
  logic [16:0] a, b;
  logic [17:0] ma, mb;
  logic [6:0]  n;
  logic        e_sxm;
  logic [15:0] rv;
  assign bx = ax[r.bx];
  always_comb begin
    unique case (r.rn)
      N_AX:  rn = ax[r.xs];
      N_MEM: rn = m1;
      N_AC:  rn = acp(r.sr, r.sr[0] ? ac[1] : ac[0], sxm);
      default: rn = r_a;
    endcase
    unique case (r.bh)
      BH_0: rb[31:16] = 16'h0;
      BH_A: rb[31:16] = r_a;
      BH_X: rb[31:16] = bx;
      BH_1: rb[31:16] = 16'h1;
    endcase
    unique case (r.bl)
      BL_0: rb[15:0] = 16'h0;
      BL_X: rb[15:0] = r.bx[0] ? ax[1] : ax[0];
      BL_1: rb[15:0] = 16'h1;
      BL_R: rb[15:0] = 16'h8000;
    endcase
    rb[39:32] = {8{rb[31]}};
    unique case (r.ma)
      MA_X0L: a = {ax[0][15] && !(r.mun && su), ax[0]};
      MA_X0H: a = {ax[2][15], ax[2]};
      MA_X1L: a = {ax[1][15], ax[1]};
      MA_C0:  a = {ac[0][31], ac[0][31:16]};
      MA_C1:  a = {ac[1][31], ac[1][31:16]};
      MA_0:   a = '0;
      MA_M2:  a = {1'b0, pv2};
      MA_W:   a = {1'b0, wq};
    endcase
    unique case (r.mb)
      MB_X0H: b = {ax[2][15], ax[2]};
      MB_X1L: b = {ax[1][15] && !(r.mun && su), ax[1]};
      MB_X1H: b = {ax[3][15], ax[3]};
      MB_M2:  b = 17'h08000;
    endcase
    unique case (r.sa)
      SA_I: n = r.sn;
      SA_X: n = bx[6:0];
      SA_C: n = r.acd ? ac[0][22:16] : ac[1][22:16];
      SA_N: n = -ac[1][22:16];
    endcase
  end
  always_ff @(posedge clk) begin
    if (r_go) begin
      rv    <= rn;
      eb    <= rb;
      ma    <= am && r.mb != MB_M2 ? {a[16], a} : {a, 1'b0};
      mb    <= {b[16], b};
      e_sxm <= sxm;
    end
    if (rst) begin
      ma <= '0;
      mb <= '0;
    end
  end

  // E: w
  assign w = e.wac ? acp(e.sr, e.sr[0] ? ac[1] : ac[0], e_sxm) : rv;

  // E: the sum
  logic [39:0] xv, yv, zv, sh, vn, res;
  logic [43:0] s;
  logic        yn, pp, zn, tie;
  logic [1:0]  cn;
  logic [15:0] lg;
  assign pp = e.y == Y_P;
  always_comb begin
    unique case (e.x)
      X_0:  xv = '0;
      X_B:  xv = eb;
      X_C0: xv = ac[0];
      X_C1: xv = ac[1];
    endcase
    unique case (e.y)
      Y_B:  yv = eb;
      Y_P:  yv = pb;
      Y_C0: yv = ac[0];
      Y_C1: yv = ac[1];
    endcase
  end
  assign yn = e.yn || (e.yabs && (e.y[0] ? ac[1][39] : ac[0][39]));
  assign zn = e.yn ^ pmn;
  assign zv = pp ? {{4{pm[35]}}, pm} ^ {40{zn}} : '0;
  assign cn = {1'b0, yn} + {1'b0, pp && zn};
  // the low 2 bits carry cn into the sum
  assign s  = {2'b00, xv, {2{cn != 0}}} + {2'b00, yv ^ {40{yn}}, cn[1], cn != 0} + {2'b00, zv, cn[1], 1'b0};
  assign tie = s[17:2] == 16'h0;
  crl_dsp_sh u_sh (.clk, .n, .ar(r.ar), .vn, .q(sh));
  always_comb begin
    unique case (e.lg)
      L_AND: lg = xv[31:16] & (yv[31:16] ^ {16{yn}});
      L_OR:  lg = xv[31:16] | (yv[31:16] ^ {16{yn}});
      default: lg = xv[31:16] ^ yv[31:16] ^ {16{yn}};
    endcase
    if (e.sh) res = sh;
    else if (e.lg != L_SUM) res = {xv[39:32], lg, xv[15:0]};
    else begin
      res = s[41:2];
      if (e.rnd) begin
        res[15:0] = '0;
        res[16]   = s[18] && !tie;
      end
    end
  end

  // E: writes. what a load and the main operation both write is or'd
  logic [1:0] mw, lh, lm, ll;
  logic       ew;
  assign ew = e_v && e.we;
  genvar gv_i;
  generate
  for (gv_i = 0; gv_i < 2; gv_i++) begin : g_ac
    logic lz;
    assign mw[gv_i] = e_v && e.acw && e.acd == 1'(gv_i);
    assign lh[gv_i] = ew && e.dr == 5'(16 + gv_i);
    assign ll[gv_i] = ew && e.dr == 5'(28 + gv_i);
    assign lm[gv_i] = ew && e.dr == 5'(30 + gv_i);
    assign lz    = lm[gv_i] && e_sxm;  // 40 bit mode: a load of m is one of all 40
    always_ff @(posedge clk) begin
      if (mw[gv_i] || lh[gv_i] || lz)
        ac[gv_i][39:32] <= mw[gv_i] ? res[39:32] : lh[gv_i] ? w[7:0] : {8{w[15]}};
      if (mw[gv_i] || lm[gv_i]) ac[gv_i][31:16] <= (res[31:16] & {16{mw[gv_i]}}) | (w & {16{lm[gv_i]}});
      if (mw[gv_i] || ll[gv_i] || lz) ac[gv_i][15:0] <= ((res[15:0] & {16{mw[gv_i]}}) | (w & {16{ll[gv_i]}})) & {16{!lz}};
      if (rst) ac[gv_i] <= '0;
    end
  end
  endgenerate

  // what the shifter takes: the accumulator R asks for as E leaves it (g_ac's values). res is late: it comes in last
  logic        vs, vlz, vh, vm, vl;
  logic [39:0] vo;
  assign vs  = r.x[0];
  assign vlz = lm[vs] && e_sxm;
  assign vh  = mw[vs] || lh[vs] || vlz;
  assign vm  = mw[vs] || lm[vs];
  assign vl  = mw[vs] || ll[vs] || vlz;
  assign vo[39:32] = vh ? (lh[vs] ? w[7:0] : {8{w[15]}}) & {8{!mw[vs]}} : ac[vs][39:32];
  assign vo[31:16] = vm ? w & {16{lm[vs]}} : ac[vs][31:16];
  assign vo[15:0]  = vl ? w & {16{ll[vs] && !vlz}} : ac[vs][15:0];
  assign vn = vo | (res & {{24{mw[vs]}}, {16{mw[vs] && !vlz}}});
`ifndef SYNTHESIS
  logic vq, up = 1'b0;   // up: there was a reset
  always_ff @(posedge clk) begin
    if (rst) up <= 1'b1;
    vq <= r.x[0];
    if (up && e_v && e.sh && u_sh.v != ac[vq]) $error("crl_dsp_alu: the shifter's operand isn't its accumulator");
  end
`endif
  generate
  for (gv_i = 0; gv_i < 4; gv_i++) begin : g_ax
    always_ff @(posedge clk) begin
      if (r_go && r.xw1 && r.xd1 == 2'(gv_i)) ax[gv_i] <= rn;
      else if (r_go && r.xw2 && r.xd2 == 2'(gv_i)) ax[gv_i] <= m2;
      else if (ew && e.dr == 5'(24 + gv_i)) ax[gv_i] <= w;
      if (rst) ax[gv_i] <= '0;
    end
  end
  endgenerate
  always_ff @(posedge clk) begin
    if (e_v) wq <= w;
    if (e_v && e.mul) begin
      pm  <= $signed(ma) * $signed(mb);
      pmn <= e.msb;
      if (e.pexp || e.mb != MB_M2) pb <= e.pexp ? pv : e.mac ? pr : '0;
      pf  <= e.mb == MB_M2 ? P_RAW : e.mac ? P_SUM : P_MUL;
    end
    if (ew && e.dr == 5'h14) pb[15:0] <= w;
    if (ew && e.dr == 5'h15) pb[31:16] <= w;
    if (ew && e.dr == 5'h16) pb[39:32] <= w[7:0];
    if (rst) begin
      pm  <= '0;
      pmn <= 1'b0;
      pb  <= '0;
      pf  <= P_SUM;
    end
  end

  // W: the flags of what E made
  logic        w_f, w_16, w_fz, w_p, w_k, w_pco, w_sx, w_sy, w_sub, w_fc, w_fo, w_lz, w_lzv;
  logic [39:0] f;
  logic        wc, wo, wz, fs;
  assign fs = f[39];
  assign wc = !w_fz && (w_k ^ (w_p && (w_pco ^ w_fc)));
  assign wo = !w_fz && ((w_sx == (w_sy ^ w_sub) && fs != w_sx) ^ (w_p && w_fo));
  assign wz = f[31:16] == 16'h0 && (w_16 || (f[39:32] == 8'h0 && f[15:0] == 16'h0));
  always_ff @(posedge clk) begin
    w_f   <= e_v && e.fw;
    w_lz  <= e_v && e.lzw;
    w_lzv <= ((xv[31:16] ^ {16{e.lzc}}) & yv[31:16]) == 16'h0;
    f     <= res;
    w_16  <= e.lg != L_SUM && !e.sh;
    w_fz  <= e.fz;
    w_p   <= pp;
    w_k   <= s[42];
    w_pco <= pco;
    w_sx  <= xv[39];
    w_sy  <= pp ? pr[39] : yv[39];
    w_sub <= yn;
    w_fc  <= pf == P_MUL ? pnn : pf == P_RAW && pco;
    w_fo  <= pf == P_RAW && !pb[39] && pr[39];
    if (r_go && r.mdw[2]) srq[15] <= r.mdv;
    if (r_go && r.mdw[1]) srq[14] <= r.mdv;
    if (r_go && r.mdw[0]) srq[13] <= r.mdv;
    if (w_f) srq[5:0] <= {f[31] == f[30], f[39:31] != 9'h000 && f[39:31] != 9'h1FF, w_16 ? f[31] : fs, wz, wo, wc};
    if (w_f && wo) srq[7] <= 1'b1;
    if (w_lz) srq[6] <= w_lzv;
    if (sr_we) srq <= sr_d & 16'hFEFF;
    if (ew && e.dr == 5'h13) srq <= w & 16'hFEFF;
    if (rst) begin
      srq  <= '0;
      w_f  <= 1'b0;
      w_lz <= 1'b0;
    end
  end
endmodule
