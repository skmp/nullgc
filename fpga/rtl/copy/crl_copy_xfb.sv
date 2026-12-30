// crl_copy_xfb: the copy's XFB lines (docs/fpga/RTL.md 6.11; mdl_copy.cpp copy_xfb), a strip at a time. The walker
// writes the strip's grid rows into the line buffer (4 rows of 8 YUYV groups: Y0 U Y1 V of a pair's grid pixels);
// output line i (pos = i s, 19 bits; s from YSCALE w/ BP_COPY bit 10, else 256) lerps rows pos >> 8 and the next
// (the last row twice) a byte at a time, a + (((b - a) t + 128) >> 8) (the 9 x 8 product, LL bytes a clock; t 0: a);
// field modes 2 / 3 write the even / odd lines, 1 none. Written line k is the strip's 32 bytes at dst + k stride + 32
// g; the strip stops at its first line not in RAM (mdl_ram_ok(la, 2 gw): the model's break, the same line in every
// strip). With S = stride / 32 < gw / 16 the model's later lines overwrite earlier ones: chunk (g, k) is skipped when
// g >= S and line k + 1 is written (RTL.md 6.11 (a)), which leaves each byte to its last writer in the model's order.
// Groups go out in the line's phys order (GUEST_FWD 0: from the end, bytes reversed) for the line writer.
module crl_copy_xfb
  import crl_copy_pkg::*;
#(
  parameter int LL = 4             // lerps a clock: 1, 2 or 4
) (
  input  logic         clk,
  input  logic         rst,
  input  cfg_t         cfg,
  input  logic [31:0]  guest_size,
  input  logic         fwd,
  input  logic         ls_v,
  input  logic [5:0]   ls_g,
  output logic         ls_done,
  input  logic         lb_we,
  input  logic [4:0]   lb_wa,
  input  logic [31:0]  lb_wd,
  input  logic [10:0]  lb_rows,
  output logic [11:0]  le4,        // the first line in use + 4 (registered; 2047 + 4 idle)
  output logic         g_v,
  output logic [31:0]  g_d,
  output logic         g_last,
  output logic [25:0]  g_a,
  input  logic         g_rdy
);
  localparam int C = 4 / LL;       // chunks a group

  (* ramstyle = "MLAB, no_rw_check" *) logic [31:0] lb [32];   // async reads (MLAB by ramstyle in Quartus)
  always_ff @(posedge clk)
    if (lb_we) lb[lb_wa] <= lb_wd;

  typedef enum logic [1:0] {X_IDLE, X_CHK, X_GEN, X_END} xs_t;
  xs_t         xs;
  logic [18:0] pos;
  logic        par_ok, sd;         // par_ok: the line is of the field (a register: line parity to lan was critical)
  logic [5:0]  g;
  logic [27:0] la, lan;
  logic [2:0]  q;                  // group issued
  logic [1:0]  j;                  // chunk
  logic [10:0] l0, l1;
  logic [7:0]  t;
  // of the copy alone , registered (constant long before a strip): the last place of a line in RAM , guest_size - 2 gw
  // (signed) ; the last position w/ another written line after it , h8 - the step to it (signed) ; both and h8 a line
  // less , for the next line's tests
  logic [28:0] lim, limn;
  logic [20:0] plim, plimn, hlimn;
  logic [18:0] h8;
  // the line's tests , registered w/ pos , la and lan (the sums and the compares were in one clock: pos to pos): made at
  // the step from the line before
  logic        okl, okn, pend, pnx, gs;
  logic        skip;
  always_comb begin
    h8     = {cfg.hsz, 8'd0};
    l0     = pos[18:8];
    t      = pos[7:0];
    skip   = gs && pnx && okn;
    ls_done = xs == X_IDLE && sd;
  end

  always_ff @(posedge clk) begin
    limn  <= lim - {14'd0, cfg.stride};
    plimn <= plim - {12'd0, cfg.s};
    hlimn <= {2'd0, h8} - {12'd0, cfg.s};
    lim  <= {1'b0, guest_size[27:0]} - {17'd0, cfg.gw, 1'b0};
    plim <= {2'd0, cfg.hsz, 8'd0} - (cfg.fm != 2'd0 ? {11'd0, cfg.s, 1'b0} : {12'd0, cfg.s});
  end

  // the line after l0 , registered: pos holds a clock in X_CHK before X_GEN reads it (pos to issue was a critical
  // path)
  always_ff @(posedge clk) l1 <= (l0 + 11'd1 < cfg.h) ? l0 + 11'd1 : l0;

  // the lerp pipe: R (line buffer read, the chunk's a and b - a) -> P (products) -> O (the group)
  logic        en;
  logic        r_v, p_v;
  logic        r_byp, p_byp, r_lst, p_lst, r_gl, p_gl;
  logic [31:0] r_a, p_a;
  logic [LL-1:0][8:0] r_d, p_d;
  logic [LL-1:0]      p_r;       // the products' bit 7: the + 128 as the last sum's carry (not one more sum here)
  logic [7:0]  tr;               // t next to the products (pos holds from X_CHK till the pipe is empty)
  logic [1:0]  r_j, p_j;
  logic [31:0] acc;
  logic        issue;
  logic [2:0]  qg;
  logic [31:0] ea, eb;
  assign en    = !g_v || g_rdy;
  // (fwd from a register of its own , static while a copy runs : the cp's has loads all over the chip)
  (* dont_merge *) logic fwd_r;
  always_ff @(posedge clk) fwd_r <= fwd;
  assign qg    = fwd_r ? q : 3'd7 - q;
  assign ea    = lb[{l0[1:0], qg}];
  assign eb    = lb[{l1[1:0], qg}];
  assign issue = xs == X_GEN && en && lb_rows > l1;

  always_ff @(posedge clk) begin
    if (rst) begin
      xs  <= X_IDLE;
      sd  <= 1'b0;
      r_v <= 1'b0;
      p_v <= 1'b0;
      g_v <= 1'b0;
    end else begin
      case (xs)
        X_IDLE:
          if (ls_v) begin
            xs  <= cfg.fm == 2'd1 ? X_IDLE : X_CHK;
            sd  <= cfg.fm == 2'd1;
            pos <= '0;
            par_ok <= !(cfg.fm[1] && cfg.fm[0]);  // line 0 is even
            pend <= 1'b0;
            pnx  <= !plim[20];
            g   <= ls_g;
            gs  <= {4'd0, ls_g} >= cfg.stride[14:5];
            la  <= {2'd0, cfg.dst};
            lan <= {2'd0, cfg.dst} + 28'(cfg.stride);
            okl <= $signed({3'd0, cfg.dst}) <= $signed(lim);
            okn <= $signed({3'd0, cfg.dst}) <= $signed(limn);
          end
        X_CHK:
          if (pend || (par_ok && !okl)) begin
            xs <= X_IDLE;
            sd <= 1'b1;
          end else if (!par_ok || skip) begin
            pos <= 19'(pos + 19'(cfg.s));
            pend <= $signed({2'b00, pos}) > $signed(hlimn);
            pnx  <= $signed({2'b00, pos}) <= $signed(plimn);
            par_ok <= cfg.fm == 2'd0 || !par_ok;
            if (par_ok) begin
              la  <= lan;
              lan <= lan + 28'(cfg.stride);
              okl <= okn;
              okn <= $signed({1'b0, lan}) <= $signed(limn);
            end
          end else begin
            xs <= X_GEN;
            q  <= '0;
            j  <= '0;
          end
        X_GEN:
          if (issue) begin
            if (t == 8'd0 || j == 2'(C - 1)) begin
              j <= '0;
              q <= q + 3'd1;
              if (q == 3'd7) xs <= X_END;
            end else j <= j + 2'd1;
          end
        X_END:
          // the line's last group taken: the next line
          if (!r_v && !p_v && !g_v) begin
            xs  <= X_CHK;
            pos <= 19'(pos + 19'(cfg.s));
            pend <= $signed({2'b00, pos}) > $signed(hlimn);
            pnx  <= $signed({2'b00, pos}) <= $signed(plimn);
            par_ok <= cfg.fm == 2'd0 || !par_ok;
            la  <= lan;
            lan <= lan + 28'(cfg.stride);
            okl <= okn;
            okn <= $signed({1'b0, lan}) <= $signed(limn);
          end
        default: xs <= X_IDLE;
      endcase
      if (en) begin
        r_v <= issue;
        p_v <= r_v;
        if (p_v && (p_byp || p_j == 2'(C - 1))) g_v <= 1'b1;
        else g_v <= 1'b0;
      end
    end
  end

  always_ff @(posedge clk)
    le4 <= {1'b0, xs == X_IDLE ? 11'h7ff : l0} + 12'd4;

  always_ff @(posedge clk) tr <= t;

  always_ff @(posedge clk)
    if (en) begin
      r_a   <= ea;
      r_byp <= t == 8'd0;
      r_j   <= j;
      r_gl  <= q == 3'd7;
      for (int k = 0; k < LL; k++) r_d[k] <= 9'(eb[8 * (LL * j + k) +: 8]) - 9'(ea[8 * (LL * j + k) +: 8]);
      p_a   <= r_a;
      p_byp <= r_byp;
      p_j   <= r_j;
      p_gl  <= r_gl;
      for (int k = 0; k < LL; k++) begin
        logic signed [17:0] pr;
        pr = $signed(r_d[k]) * $signed({1'b0, tr});
        p_d[k] <= pr[16:8];
        p_r[k] <= pr[7];
      end
      if (p_v) begin
        logic [31:0] a2;
        a2 = acc;
        for (int k = 0; k < LL; k++) a2[8 * (LL * p_j + k) +: 8] = p_a[8 * (LL * p_j + k) +: 8] + p_d[k][7:0] + 8'(p_r[k]);
        if (p_byp) a2 = p_a;
        acc <= a2;
        if (p_byp || p_j == 2'(C - 1)) begin
          g_d    <= fwd_r ? a2 : {a2[7:0], a2[15:8], a2[23:16], a2[31:24]};
          g_last <= p_gl;
          g_a    <= la[25:0] + {15'd0, g, 5'd0};
        end
      end
    end

`ifndef SYNTHESIS
  // the line's tests from its own position and addresses
  always_ff @(posedge clk)
    if (!rst && xs == X_CHK) begin
      if (pend != (pos > h8) || pnx != ($signed({2'b00, pos}) <= $signed(plim))) $error("crl_copy_xfb: pos %0d's tests", pos);
      if (okl != ($signed({1'b0, la}) <= $signed(lim)) || okn != ($signed({1'b0, lan}) <= $signed(lim)))
        $error("crl_copy_xfb: line %0h's tests", la);
      if (gs != ({4'd0, g} >= cfg.stride[14:5])) $error("crl_copy_xfb: group %0d's place in the stride", g);
    end
  // the lerp's rounding in one sum , t's copy
  logic [LL-1:0][7:0] pc;
  always_ff @(posedge clk) begin
    if (en)
      for (int k = 0; k < LL; k++) pc[k] <= 8'(($signed(r_d[k]) * $signed({1'b0, t}) + 18'sd128) >>> 8);
    if (!rst && r_v && tr != t) $error("crl_copy_xfb: t moved under the products");
    if (!rst && p_v && !p_byp)
      for (int k = 0; k < LL; k++)
        if (8'(p_d[k][7:0] + 8'(p_r[k])) != pc[k]) $error("crl_copy_xfb: lerp %0d's rounding", k);
  end
`endif
endmodule
