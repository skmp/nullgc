// crl_cp_list: a SEGMENT's tile table and tile lists (docs/fpga/RTL.md 6.12, COMMANDS.md 5.2 , 5.3). First a pass
// over the whole table (the model checks every entry before a tile runs): t < 340 and not listed twice (an 8-bit
// segment tag a tile, 512 x 8 in an M10K; every 255 segments a pass clears them), else error 0x06. Then the table
// again, a beat an entry, into the sequencer's tile FIFO and the chain walker's; per tile the chunk chain (64-byte
// chunks, 15 refs and the next pointer; a pointer 0 or not 64-byte aligned, or a count of 0, is error 0x04), the
// next chunk asked as soon as the previous one's last beat is in. The refs leave a clock each with their tile.
// After polly2-rtl polly2-core/rtl/lists/object_list_parser.sv (a pure list walker: entries out, links followed).
module crl_cp_list
  import crl_cp_pkg::*;
#(
  parameter int RW = 28   // a ref's bits (crl_cp_rec's STRIPS 2 : 29)
) (
  input  logic        clk,
  input  logic        rst,
  input  logic        go,      // low : no new read (an error)
  input  logic        start,   // a SEGMENT : tt_i , nt_i taken
  input  logic [31:0] tt_i,
  input  logic [8:0]  nt_i,
  output logic        pre_ok,  // the table pass found no error
  output logic        err_v,
  output logic [3:0]  err_c,
  output logic [31:0] err_d,
  // memory (client 1)
  output logic        rq_v,
  input  logic        rq_rdy,
  output logic [27:0] rq_a,
  output logic [5:0]  rq_n,
  input  logic        rv_v,
  input  logic [127:0] rv_d,
  // tiles to the sequencer
  output logic        tq_v,
  input  logic        tq_pop,
  output logic [8:0]  tq_t,
  output logic [9:0]  tq_xy,    // {ty , tx}
  output logic        tq_last,  // the table's last tile
  // refs
  output logic        r_v,
  input  logic        r_rdy,
  output logic [28:0] r_ref,
  output logic [8:0]  r_k,      // the tile's place in the table
  output logic [9:0]  r_xy,     // {ty , tx}
  output logic        r_lr,     // the tile's last ref
  output logic        r_lt      // the table's last tile
);
  typedef enum logic [2:0] {S_IDLE, S_CLR, S_PRE, S_PREW, S_RUN} st_t;
  st_t         st;
  logic [31:0] tt;     // the segment's table , its tiles (taken at start : the next command's payload changes them)
  logic [8:0]  ntiles;
  logic [7:0]  cur;
  logic [8:0]  ca;     // clear pass address , pass entries asked
  logic [8:0]  pl;     // pass entries left to ask
  logic [5:0]  pn;     // the pass's next read : min(pl , 32)
  assign pn = pl > 9'd32 ? 6'd32 : 6'(pl);
  logic [8:0]  pin;    // pass beats in
  // tags
  logic        tw, va, vb, vc, bad;
  logic [8:0]  twa, ta, tb, tc;
  logic [7:0]  twd, tq;
  logic [31:0] wb;
  // entries
  logic [8:0]  ne, ek;
  logic [3:0]  ert, erc, ert_n, erc_n;
  logic [8:0]  ne_n;
  logic        e_ok;   // registered : an entries read fits both fifos , entries left
  logic        eg;     // an entries read taken , counted a clock late (en_q entries)
  logic [2:0]  en_q;
  logic        ce_v, ce_pop, ce_lt, ce_b;
  logic [8:0]  ce_k;
  logic [9:0]  ce_xy, exy;
  assign exy = txy(rv_d[8:0]);  // an entry's tile (checked by the pass)
  logic [31:0] ce_c, ce_n;
  // chain walker
  logic        cw, cwait;
  logic [31:0] cc, crem;
  logic [8:0]  kk;
  logic [9:0]  kt;
  logic        klt;
  logic [4:0]  lres;
  logic [3:0]  ldl;
  // lr_ok : lres <= 12 , a flop ; lres's change : 4 a chunk asked , less the beats w/o refs and the beats of refs gone
  logic        lr_ok;
  logic        ch_s, ch_rq, en_rq, ci_full, ci_v, ci_lt;
  logic        cg;     // a chunk asked , counted a clock late (the next one isn't asked before : cwait , or cw down)
  logic [2:0]  nl;     // the beats of the next entries' read , as old as e_ok
  logic [1:0]  cb;
  logic [23:0] ci_q;
  logic [3:0]  rc, bj, nr;
  logic        lb;
  // run reads : chunk or entries , beats
  logic        rk_v, rk_q, chb, enb;
  logic [2:0]  rk_n, rb;
  // ref beats
  logic         lq_v, lpop;
  logic [23+4*RW:0] lq_q;
  logic [1:0]   ln;
  logic         rk_full, lq_full, ce_full, tq_full;

  crl_cp_ram #(.W(8), .D(512), .LAT(1)) u_tag (.clk, .we(tw), .wa(twa), .wd(twd), .re(va), .ra(ta), .rd(tq));
  assign va  = (st == S_PRE || st == S_PREW) && rv_v;
  assign ta  = rv_d[8:0];
  assign bad = vb && (tb >= 9'd340 || tq == cur || (vc && tc == tb));
  assign tw  = st == S_CLR || (vb && !bad);
  assign twa = st == S_CLR ? ca : tb;
  assign twd = st == S_CLR ? 8'd0 : cur;

  assign rc    = crem > 32'd15 ? 4'd15 : crem[3:0];
  // (u_ci can't fill : lres holds 4 a chunk until its beats are used , 4 chunks at most)
  assign ch_s  = cw && !cwait && lr_ok;
  assign ch_rq = st == S_RUN && go && ch_s;
  assign en_rq = st == S_RUN && go && !ch_rq && e_ok;
  assign ne_n  = ne + (eg ? 9'(en_q) : 9'd0);
  assign ert_n = ert + (eg ? 4'(en_q) : 4'd0) - 4'(tq_pop && tq_v);
  assign erc_n = erc + (eg ? 4'(en_q) : 4'd0) - 4'(ce_pop);
  // (the address and the count w/o go : looked at only w/ rq_v)
  assign rq_v = st == S_PRE ? go : ch_rq || en_rq;
  always_comb
    if (st == S_PRE) begin
      rq_a = tt[27:0] + {15'd0, ca, 4'd0};
      rq_n = pn;
    end else if (ch_s) begin
      rq_a = {cc[27:6], 6'd0};
      rq_n = 6'd4;
    end else begin
      rq_a = tt[27:0] + {15'd0, ne, 4'd0};
      rq_n = 6'(nl);
    end

  crl_fifo #(.W(4), .LG(4)) u_rk (.clk, .rst, .push(rq_v && rq_rdy && st == S_RUN), .d({ch_rq, rq_n[2:0]}),
    .full(rk_full), .pop(rv_v && st == S_RUN && rb + 3'd1 == rk_n), .v(rk_v), .q({rk_q, rk_n}));
  assign chb = rv_v && st == S_RUN && rk_q;
  assign enb = rv_v && st == S_RUN && !rk_q;

  // per chunk : refs , last of its tile , k , t , last tile
  crl_fifo #(.W(25), .LG(4)) u_ci (.clk, .rst, .push(ch_rq && rq_rdy), .d({rc, crem <= 32'd15, kk, kt, klt}),
    .full(ci_full), .pop(chb && cb == 2'd3), .v(ci_v), .q({ci_q, ci_lt}));
  // beat cb of a chunk of rc refs holds min(max(rc - 4 cb , 0) , 4) of them (3 in the last beat)
  always_comb begin
    bj = ci_q[23:20] - {cb, 2'd0};
    nr = ci_q[23:20] <= {cb, 2'd0} ? 4'd0 : bj > 4'd4 ? 4'd4 : bj;
    if (cb == 2'd3 && nr > 4'd3) nr = 4'd3;
    lb = ci_q[19] && {1'b0, ci_q[23:20]} <= {1'b0, cb, 2'd0} + 5'd4;
  end
  assign ldl = (cg ? 4'd4 : 4'd0) - 4'(chb && nr == 0) - 4'(lpop);
  crl_fifo #(.W(24 + 4 * RW), .LG(4)) u_lq (.clk, .rst, .push(chb && nr != 0), .d({rv_d[96+:RW], rv_d[64+:RW], rv_d[32+:RW],
    rv_d[0+:RW], nr[2:0], lb, ci_q[18:0], ci_lt}), .full(lq_full), .pop(lpop), .v(lq_v), .q(lq_q));
  assign r_v   = lq_v;
  generate
  if (RW == 28) begin : g_rr
    assign r_ref = 29'(lq_q[28*ln+24+:28]);
  end else begin : g_rr
    // (a mux : 29 ln would be a DSP block's product)
    logic [RW-1:0] rr [4];
    always_comb for (int i = 0; i < 4; i++) rr[i] = lq_q[RW*i+24+:RW];
    assign r_ref = 29'(rr[ln]);
  end
  endgenerate
  assign r_k   = lq_q[19:11];
  assign r_xy  = lq_q[10:1];
  assign r_lt  = lq_q[0];
  assign r_lr  = lq_q[20] && 3'(ln) + 3'd1 == lq_q[23:21];
  assign lpop  = r_v && r_rdy && 3'(ln) + 3'd1 == lq_q[23:21];

  // (ce_b : the entry's chain is bad , 0x04)
  crl_fifo #(.W(85), .LG(3)) u_ce (.clk, .rst, .push(enb), .d({exy, ek, rv_d[63:32], rv_d[95:64],
    ek + 9'd1 == ntiles, rv_d[95:64] == 0 || rv_d[63:32] == 0 || rv_d[37:32] != 0}), .full(ce_full), .pop(ce_pop),
    .v(ce_v), .q({ce_xy, ce_k, ce_c, ce_n, ce_lt, ce_b}));
  crl_fifo #(.W(20), .LG(3)) u_tq (.clk, .rst, .push(enb), .d({rv_d[8:0], exy, ek + 9'd1 == ntiles}), .full(tq_full),
    .pop(tq_pop), .v(tq_v), .q({tq_t, tq_xy, tq_last}));
  assign ce_pop = st == S_RUN && go && !cw && ce_v;

  always_ff @(posedge clk) begin
    if (start) begin
      tt     <= tt_i;
      ntiles <= nt_i;
    end
    tb <= ta;
    tc <= tb;
    wb <= rv_d[31:0];
    if (ce_pop) begin
      cc   <= ce_c;
      crem <= ce_n;
      kk   <= ce_k;
      kt   <= ce_xy;
      klt  <= ce_lt;
    end else begin
      if (ch_rq && rq_rdy) crem <= crem > 32'd15 ? crem - 32'd15 : 32'd0;
      if (chb && cb == 2'd3 && !ci_q[19]) cc <= rv_d[127:96];
    end
    if (rst) begin
      st     <= S_IDLE;
      cur    <= 8'd255;
      pre_ok <= 1'b0;
      err_v  <= 1'b0;
      cw     <= 1'b0;
      cwait  <= 1'b0;
      ne     <= '0;
      ek     <= '0;
      ert    <= '0;
      erc    <= '0;
      e_ok   <= 1'b0;
      eg     <= 1'b0;
      cg     <= 1'b0;
      lres   <= '0;
      lr_ok  <= 1'b1;
      cb     <= '0;
      ln     <= '0;
      rb     <= '0;
      pin    <= '0;
      vb     <= 1'b0;
      vc     <= 1'b0;
      ca     <= '0;
    end else begin
      vb    <= va;
      vc    <= vb;
      err_v <= 1'b0;
      if (start) begin
        pre_ok <= 1'b0;
        ca     <= '0;
        pl     <= nt_i;
        ek     <= '0;
        if (cur == 8'd255) st <= S_CLR;
        else begin
          cur <= cur + 8'd1;
          st  <= S_PRE;
        end
      end else
        case (st)
          S_CLR: begin
            ca <= ca + 9'd1;
            if (ca == 9'd511) begin
              cur <= 8'd1;
              st  <= S_PRE;
            end
          end
          S_PRE:
            if (rq_v && rq_rdy) begin
              ca <= ca + 9'(pn);
              pl <= pl - 9'(pn);
              if (pl <= 9'd32) st <= S_PREW;
            end
          S_PREW:
            if (pin == ntiles && !vb && !vc && go && !err_v) begin
              st     <= S_RUN;
              pre_ok <= 1'b1;
            end
          default: ;
        endcase
      // the pass : beats outstanding , the first bad entry stops it (go falls)
      pin <= start ? 9'd0 : pin + 9'(va);
      if (bad && go) begin
        err_v <= 1'b1;
        err_c <= 4'h6;
        err_d <= wb;
      end
      // run : entries , chains , ref beats
      if (rv_v && st == S_RUN) rb <= rb + 3'd1 == rk_n ? 3'd0 : rb + 3'd1;
      ne   <= start ? 9'd0 : ne_n;
      ert  <= ert_n;
      erc  <= erc_n;
      eg   <= !start && en_rq && rq_rdy;
      en_q <= rq_n[2:0];
      nl   <= ntiles - ne > 9'd4 ? 3'd4 : 3'(ntiles - ne);
      cg   <= ch_rq && rq_rdy;
      // (not 2 clocks after a read taken : ne , ert , erc have every read before)
      e_ok <= !start && !(en_rq && rq_rdy) && !eg && ne != ntiles && ert <= 4'd4 && erc <= 4'd4;
      if (enb) ek <= ek + 9'd1;
      if (ce_pop) begin
        cw <= 1'b1;
        if (ce_b) begin
          err_v <= 1'b1;
          err_c <= 4'h4;
          err_d <= ce_c;
        end
      end
      if (ch_rq && rq_rdy) begin
        cwait <= crem > 32'd15;
        cw    <= crem > 32'd15;
      end
      if (chb) cb <= cb + 2'd1;
      if (chb && cb == 2'd3 && !ci_q[19]) begin
        cwait <= 1'b0;
        if (rv_d[127:96] == 0 || rv_d[101:96] != 0) begin
          err_v <= 1'b1;
          err_c <= 4'h4;
          err_d <= rv_d[127:96];
        end
      end
      lres  <= lres + {ldl[3], ldl};
      lr_ok <= 5'(lres + {ldl[3], ldl}) <= 5'd12;
      if (r_v && r_rdy) ln <= lpop ? 2'd0 : ln + 2'd1;
    end
  end
`ifndef SYNTHESIS
  logic seen;  // a reset was (the registers are random before it)
  initial seen = 1'b0;
  always_ff @(posedge clk)
    if (rst) seen <= 1'b1;
    else if (seen) begin
      if (en_rq && 9'(nl) != (ntiles - ne > 9'd4 ? 9'd4 : ntiles - ne)) $error("crl_cp_list: the entries' read isn't what is left");
      if (cg && ch_rq) $error("crl_cp_list: a chunk asked for w/ the last one not counted");
    end
`endif
endmodule
