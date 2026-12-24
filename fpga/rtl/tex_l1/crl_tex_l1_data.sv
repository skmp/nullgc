// crl_tex_l1_data: tex_l1's queue head, data banks and output (docs/fpga/RTL.md 6.5). Entries leave the queue in
// order. An entry first writes its fills (the oldest ring slots, 3 clocks a line: beat 0 to groups 0 and 1, beat 1
// to 2 and 3), then reads its groups: per bank a clock the first group leader not read yet, the taps of that group
// with it; a second group in a bank costs a clock. Fills are written only at the head, so every older entry has read
// the line a fill replaces (the tags gave the way long before).
//
// Banks: 8 x 2^SB x 64 (4 M10K each), group g (DDR3 order) of the line in set s, way w at bank
// {g[1] ^ s[1], g[0], s[0]}, word {s[SB-1:1], w}: a line's groups are in 4 banks, adjacent lines (s[0]) and the 2
// lines apart of RGBA8 (s[1]) apart, and a beat's two groups go to fixed banks (no write mux).
//
// Head: the entry is decoded into H as it leaves the queue (each slot's bank one hot, the group leaders before its
// own in that bank), so a round's picks are a few LUT levels off H and the read mask rdn.
//
// Output: a word a pass, the group of each slot (slot p * 4 + t, pixel p, tap t); slots that are not taps hold old
// data. The banks' read registers hold while their data waits (re low), so the output register is the only copy:
// reads for a new pass issue only when the word they land in is free or taken in the same clock.
module crl_tex_l1_data #(
  parameter  int PX = 2,
  parameter  int SB = 9,
  parameter int NS = PX * 4,
  parameter int SL = $clog2(NS),
  parameter int LA = 21,
  parameter int SF = SB + 4 + SL,
  parameter int EW = NS * SF + 7
) (
  input  logic                 clk,
  input  logic                 rst,
  // queue head
  input  logic                 h_v,
  input  logic [EW-1:0]        h_d,
  output logic                 h_pop,
  // fill ring head
  input  logic                 f_rdy,
  input  logic [LA:0]          f_key,
  input  logic                 f_way,
  output logic                 f_re,
  output logic                 f_beat,
  input  logic [127:0]         f_d,
  output logic                 f_free,
  // groups
  output logic                 o_v,
  input  logic                 o_rdy,
  output logic [NS-1:0][63:0]  o_d,
  output logic                 o_hi,
  output logic                 busy
);
  // ------------------------------------------------------------------------------------------------ the entry
  // H: the head entry , decoded as it leaves the queue (pml: the group leaders before a slot's own in its bank , a
  // leader is read when they all are) ; loaded when empty or popped
  logic                  hv, hpop;
  logic [NS-1:0]         srv, lead;
  logic [NS-1:0][NS-1:0] pml;
  logic [NS-1:0][SL-1:0] gl;
  logic [NS-1:0][SB-1:0] ad;
  logic [NS-1:0][2:0]    bk;
  logic [2:0]            nf;
  logic                  first, last, hi, r1;
  assign h_pop = h_v && (!hv || hpop);
  logic [NS-1:0]         d_v, d_ld;
  logic [NS-1:0][SB-1:0] d_st;
  logic [NS-1:0][1:0]    d_pg;
  logic [NS-1:0]         d_w;
  logic [NS-1:0][SL-1:0] d_gl;
  logic [NS-1:0][2:0]    d_b;
  logic [NS-1:0][NS-1:0] d_pm, d_pml;
  always_comb begin
    for (int s = 0; s < NS; s++) begin
      {d_v[s], d_st[s], d_pg[s], d_w[s], d_gl[s]} = h_d[s*SF+:SF];
      d_b[s]  = {d_pg[s][1] ^ d_st[s][1], d_pg[s][0], d_st[s][0]};
      d_ld[s] = d_v[s] && d_gl[s] == SL'(s);
    end
    for (int s = 0; s < NS; s++)
      for (int k = 0; k < NS; k++) d_pm[s][k] = k < s && d_ld[k] && d_b[k] == d_b[s];
    for (int s = 0; s < NS; s++) d_pml[s] = d_pm[d_gl[s]];
  end
  always_ff @(posedge clk) begin
    if (h_pop) begin
      {r1, nf, first, last, hi} <= h_d[EW-1-:7];
      for (int s = 0; s < NS; s++) begin
        srv[s]  <= d_v[s];
        lead[s] <= d_ld[s];
        gl[s]   <= d_gl[s];
        pml[s]  <= d_pml[s];
        bk[s]   <= d_b[s];
        ad[s]   <= {d_st[s][SB-1:1], d_w[s]};
      end
    end
    if (rst) hv <= 1'b0;
    else if (!hv || hpop) hv <= h_v;
  end

  // ------------------------------------------------------------------------------------------------ fills
  logic [1:0]  fs;
  logic [2:0]  fc;
  logic        fpend, ffin;
  logic [SB-1:0] fset;
  // ffin: the entry's fills are written (registered , cleared at the pop)
  assign fpend  = hv && nf != 3'd0 && !ffin;
  assign f_re   = (fs == 2'd0 && fpend && f_rdy) || fs == 2'd1;
  assign f_beat = fs == 2'd1;
  assign f_free = fs == 2'd2;
  assign fset   = f_key[SB-1:0];

  // ------------------------------------------------------------------------------------------------ reads
  logic [NS-1:0]       rdn, rnow, ua, cap, dnc;
  logic [7:0][NS-1:0]  cand;
  logic [7:0]          re, we;
  logic [7:0][SB-1:0]  ra, wa;
  logic [7:0][63:0]    rd, wd;
  logic                qp, qnew, qdone, qhi, cap_ok, rd_go, done, fresh, dn, dn_n;
  logic [NS-1:0]       qcap;
  logic [NS-1:0][2:0]  qbs;

  assign cap_ok = qp && (!qnew || !o_v || o_rdy);
  assign rd_go  = hv && !fpend && fs == 2'd0 && (!qp || cap_ok);
  always_comb begin
    // a leader is read when it is not yet and the ones before it in its bank are ; a slot is captured with its leader
    for (int s = 0; s < NS; s++) begin
      rnow[s] = lead[s] && !rdn[s] && !(|(pml[s] & ~rdn));  // |: sv2v makes '0 in a loop a non-constant (quartus)
      cap[s]  = srv[s] && !rdn[gl[s]] && !(|(pml[s] & ~rdn));
    end
    for (int b = 0; b < 8; b++) begin
      for (int s = 0; s < NS; s++) cand[b][s] = rnow[s] && bk[s] == 3'(b);
      // the read register holds only while its data waits (qp , not captured) ; else it reads , what it reads is
      // only taken when a candidate was there (qcap)
      re[b]   = !qp || cap_ok;
      ra[b] = '0;
      for (int s = 0; s < NS; s++)
        if (cand[b][s]) ra[b] = ra[b] | ad[s];
      // fills: beat k to groups {k , 0} and {k , 1}
      we[b] = fs != 2'd0 && b[2] == ((fs == 2'd2) ^ fset[1]) && b[0] == fset[0];
      wa[b] = {fset[SB-1:1], f_way};
      wd[b] = f_d[(b >> 1 & 1)*64+:64];
    end
    // done: this round reads the last groups ; the entry's r1 for its first round , else registered by the round
    // before (dn_n: what is left after this round is one a bank at most)
    done = fresh ? r1 : dn;
    ua   = lead & ~rdn & ~rnow;
    for (int s = 0; s < NS; s++) dnc[s] = ua[s] && |(pml[s] & ua);
    dn_n = dnc == '0;
    hpop = rd_go && done;
  end

  genvar gv_b;
  generate
  for (gv_b = 0; gv_b < 8; gv_b++) begin : g_bank
    crl_sdp #(.W(64), .D(1 << SB)) u_ram (
      .clk(clk), .we(we[gv_b]), .wa(wa[gv_b]), .wd(wd[gv_b]), .re(re[gv_b]), .ra(ra[gv_b]), .rd(rd[gv_b])
    );
  end
  endgenerate

  always_ff @(posedge clk) begin
    if (rd_go) begin
      qcap  <= cap;
      qbs   <= bk;
      qnew  <= first && fresh;
      dn    <= dn_n;
      qdone <= last && done;
      qhi   <= hi;
    end
    if (cap_ok) begin
      for (int s = 0; s < NS; s++)
        if (qcap[s]) o_d[s] <= rd[qbs[s]];
      o_hi <= qhi;
    end
    if (rst) begin
      qp  <= 1'b0;
      o_v <= 1'b0;
      rdn <= '0;
      fs  <= 2'd0;
      fc  <= '0;
      ffin  <= 1'b0;
      fresh <= 1'b1;
    end else begin
      if (hpop) fresh <= 1'b1;
      else if (rd_go) fresh <= 1'b0;
      if (rd_go) qp <= 1'b1;
      else if (cap_ok) qp <= 1'b0;
      if (cap_ok) o_v <= qdone;
      else if (o_rdy) o_v <= 1'b0;
      if (hpop) rdn <= '0;
      else if (rd_go) rdn <= rdn | rnow;
      case (fs)
        2'd0: if (fpend && f_rdy) fs <= 2'd1;
        2'd1: fs <= 2'd2;
        default: fs <= 2'd0;
      endcase
      if (hpop) begin
        fc   <= '0;
        ffin <= 1'b0;
      end else if (fs == 2'd2) begin
        fc <= fc + 1'b1;
        if (fc + 1'b1 == nf) ffin <= 1'b1;
      end
    end
  end
  assign busy = hv || qp || o_v || fs != 2'd0;
endmodule
