// crl_su_pl: the planes and the setup store's quads (docs/fpga/SETUP.md 3 , 5). An entry of crl_su_op every 2 clocks, x then y;
// p<n> is n clocks after its issue:
//   p1 the differences to v0  p2-p4 the slope's two products, their sum (51 bits)  p5 << 5 >> ex  p6-p8 the slope (colours:
//   its top) times the anchor less v0 in two products  p9 , p10 their sum over x and y and the cut to 2^-1 at v0 -> k
// then 1 or 2 clocks of words (k sx sy) into the quad being put together, which goes out when the next one starts. The header's
// quads (0-2 , 11 w/ tk , 3 w/ the flags) are put together apart and go out in clocks the planes leave free. Quad 3 is ready a
// clock after the prim's end entry is taken, 10 before the planes' last quad, which is the prim's last (o_last): 3 planes, the
// most in 6 clocks, fill 5 quads, so it finds a free one. o_we: the halves of the quad that are written. ce: the whole unit waits for o_rdy.
module crl_su_pl (
  input  logic         clk,
  input  logic         rst,
  input  logic [5:0]   wp,
  output logic [5:0]   rp,
  input  logic [9:0]   e_tag,
  input  logic [80:0]  e_d,
  input  logic [3:0]   hw,
  output logic         h_done,
  output logic [4:0]   h_a,
  input  logic [63:0]  h_d,
  input  logic [3:0]   wj,
  output logic [3:0]   w_a,
  input  logic [30:0]  w0_d,
  input  logic [25:0]  w1_d,
  output logic [3:0]   v_a,
  input  logic [31:0]  v_d,
  output logic [2:0]   sl_a,     // the setup slot of a job
  input  logic [5:0]   sl_d,
  output logic         o_v,
  input  logic         o_rdy,
  output logic [5:0]   o_slot,
  output logic [5:0]   o_q,
  output logic [1:0]   o_we,
  output logic [127:0] o_d,
  output logic         o_last
);
  logic ce;
  assign ce = !o_v || o_rdy;

  // ============================================================ issue
  logic        ph, hv, ed, is, ep;
  logic [3:0]  pj;
  logic [1:0]  kd;
  logic [2:0]  pn, pn1;  // planes issued , the one at p1
  assign kd = e_tag[9:8];
  assign hv = rp != wp;
  assign ed = hv && kd == 2'd3 && !ph;
  assign is = ph || (hv && kd != 2'd3 && wj != pj);
  logic [10:1] v, a;     // v[n] , a[n]: a clock of a plane at p<n> , its axis
  logic [11:1] f;        // a prim's end
  logic [8:1]  col;
  logic [5:1]  tc;
  logic [5:1][2:0] j;
  logic signed [26:0] d1, d2, qa, qb, qc;
  logic [34:0] ie;
  assign {qc, qb, qa} = e_d;
  always_ff @(posedge clk)
    if (rst) begin
      ph <= 1'b0;
      rp <= '0;
      pj <= '0;
      pn <= '0;
      v  <= '0;
      f  <= '0;
    end else if (ce) begin
      ph <= is && !ph;
      if ((is && !ph) || ep) rp <= rp + 6'd1;
      if (ep) pj <= pj + 4'd1;
      if (is && ph) pn <= pn + 3'd1;
      v <= {v[9:1], is};
      f <= {f[10:1], ep};
    end
  always_ff @(posedge clk)
    if (ce) begin
      a <= {a[9:1], ph};
      j <= {j[4:1], pj[2:0]};
      if (!ph) begin
        d1  <= qb - qa;
        d2  <= qc - qa;
        ie  <= {e_tag[7:0], qa};
        pn1 <= pn;
      end
      col <= {col[7:1], ph ? col[1] : kd == 2'd1};
      tc  <= {tc[4:1], ph ? tc[1] : kd == 2'd2};
    end

  // ============================================================ the slopes
  logic signed [52:0] s0, s1;
  logic signed [50:0] n4;
  logic signed [55:0] n5, f5;
  logic [4:0]         ex2, ex3, ex4;
  assign w_a = {j[1], a[1]};
  crl_su_m27 #(.AW(27), .BW(26)) u_s0 (.clk, .ce, .la(1'b1), .lb(1'b1), .a(d1), .b(w0_d[25:0]), .p(s0));
  crl_su_m27 #(.AW(27), .BW(26)) u_s1 (.clk, .ce, .la(1'b1), .lb(1'b1), .a(d2), .b(w1_d), .p(s1));
  assign n5 = {n4, 5'd0};
  always_ff @(posedge clk)
    if (ce) begin
      ex2 <= w0_d[30:26];
      ex3 <= ex2;
      ex4 <= ex3;
      n4  <= s0[50:0] + s1[50:0];
      f5  <= n5 >>> ex4;
    end

  // ============================================================ the constant
  logic [55:0]        s5;
  logic [15:0]        c5, v0, cb;
  logic signed [42:0] pl, pm;
  logic signed [33:0] lo, rf;
  assign v_a = {j[5], a[5]};
  assign {v0, cb} = v_d;
  assign s5 = col[5] ? {{16{f5[55]}}, f5[55:16]} : f5;
  assign c5 = cb + (tc[5] ? 16'd0 : 16'd6);
  crl_su_m27 #(.AW(27), .AU(1'b1), .BW(16)) u_pl (.clk, .ce, .la(1'b1), .lb(1'b1), .a(s5[26:0]), .b(c5), .p(pl));
  crl_su_m27 #(.AW(27), .AU(1'b1), .BW(16)) u_ph (.clk, .ce, .la(1'b1), .lb(1'b1), .a(s5[53:27]), .b(c5), .p(pm));
  crl_su_m18 #(.AW(16), .BW(18), .A0U(1'b1), .A1U(1'b1)) u_lo (.clk, .ce, .la0(1'b1), .lb0(1'b1), .la1(1'b1), .lb1(1'b1),
    .a0({2'd0, s5[13:0]}), .b0({4'd0, v0[13:0]}), .a1(f5[15:0]), .b1({{2{v0[15]}}, v0}), .p0(lo), .p1(rf));
  // the cut: k = q0 2^15 + sum s c - r - ((-(sum s v0 + r)) & 0x3FFF) : nr -r , nl -sum s v0 mod 2^14
  logic [32:0] nr;
  logic [17:0] nh, ka;
  logic [13:0] nl, lc;
  assign nh = col[8] ? {nr[32], nr[32:16]} : 18'd0;
  assign lc = nl + nh[13:0];
  // the sum starts from q0 2^15 ; cr: a slope's bits 54 and 55
  logic [9:0]  cr6, cr7, cr8;
  logic [63:0] t8, k9, ab, kb, k;
  logic [34:0] io;
  logic [26:0] q8;
  logic [7:0]  wa8, wa9, wab;
  logic        cl9, clb;
  logic [2:0]  po;       // the plane at p8
  crl_mlab #(.W(35), .D(8)) u_i (.clk, .we(ce && v[1] && !a[1]), .wa(pn1), .wd(ie), .ra(po), .rd(io));
  assign {wa8, q8} = io;
  assign ab = a[8] ? k9 : {{22{q8[26] && !col[8]}}, col[8] ? {19'd0, q8[23:16]} : q8, 15'd0};
  assign kb = k9 + {{46{ka[17]}}, ka};
  always_ff @(posedge clk)
    if (ce) begin
      // less s[55:54] c
      cr6 <= (s5[55] ? {c5[8:0], 1'b0} : 10'd0) - (s5[54] ? c5[9:0] : 10'd0);
      cr7 <= cr6;
      cr8 <= cr7;
      t8  <= {{21{pl[42]}}, pl} + {pm[36:0], 27'd0};
      nr  <= (a[7] ? nr : 33'd0) - rf[32:0];
      nl  <= (a[7] ? nl : 14'd0) - lo[13:0];
      ka  <= nh - {4'd0, lc};
      if (v[8]) k9 <= {ab[63:54] - cr8, ab[53:0]} + t8;
      if (v[8] && !a[8]) {cl9, wa9} <= {col[8], wa8};
      if (v[9] && a[9]) begin
        // colours: in both halves
        k          <= {cl9 ? kb[31:0] : kb[63:32], kb[31:0]};
        {clb, wab} <= {cl9, wa9};
      end
    end

  // the slopes' words wait in a LUT RAM
  logic [63:0] s6, sr, sx;
  logic [2:0]  px6, pr;
  logic        b0, b1;
  assign b0 = v[10] && a[10];
  always_ff @(posedge clk)
    if (rst) begin
      po  <= '0;
      px6 <= '0;
      pr  <= '0;
      b1  <= 1'b0;
    end else if (ce) begin
      if (v[8] && !a[8]) po <= po + 3'd1;
      if (v[6] && a[6]) px6 <= px6 + 3'd1;
      if (b1) pr <= pr + 3'd1;
      b1 <= b0;
    end
  always_ff @(posedge clk)
    if (ce) begin
      s6 <= {col[5] ? s5[31:0] : {{8{s5[55]}}, s5[55:32]}, s5[31:0]};
      if (b0) sx <= sr;
    end
  crl_mlab #(.W(64), .D(16)) u_sd (.clk, .we(ce && v[6]), .wa({px6, a[6]}), .wd(s6), .ra({pr, b1}), .rd(sr));

  // ============================================================ the words into their lanes: b0 , then b1
  logic [3:0]   en;
  logic [5:0]   iq;
  logic [1:0]   m0, m1, m2;   // 0 k , 1 the RAM's (b0 sx , b1 sy) , 2 sx
  logic         m3;
  logic [127:0] in;
  always_comb begin
    en = '0;
    iq = wab[7:2] + 6'(b1 && (!clb || wab[1]));
    if (!clb) begin
      if (b0) en = wab[1] ? 4'b1100 : 4'b1111;
      if (b1) en = wab[1] ? 4'b1111 : 4'b0011;
      m0 = !b1 ? 2'd0 : wab[1] ? 2'd2 : 2'd1;
      m1 = m0;
      m2 = !b1 && wab[1] ? 2'd0 : 2'd1;
      m3 = b1 || !wab[1];
    end else begin
      if (b0) en = wab[1] ? (wab[0] ? 4'b1000 : 4'b1100) : 4'b0000;
      if (b1)
        case (wab[1:0])
          2'd0: en = 4'b0111;
          2'd1: en = 4'b1110;
          2'd2: en = 4'b0001;
          default: en = 4'b0011;
        endcase
      m0 = wab[1:0] == 2'd0 ? 2'd0 : wab[1:0] == 2'd2 ? 2'd1 : 2'd2;
      m1 = wab[1:0] == 2'd0 ? 2'd2 : wab[1:0] == 2'd1 ? 2'd0 : 2'd1;
      m2 = !b1 ? 2'd0 : wab[0] ? 2'd2 : 2'd1;
      m3 = b1 || !wab[0];
    end
  end
  assign in[31:0]   = m0 == 0 ? k[31:0] : m0[1] ? sx[31:0] : sr[31:0];
  assign in[63:32]  = m1 == 0 ? k[63:32] : m1[1] ? sx[63:32] : sr[63:32];
  assign in[95:64]  = m2 == 0 ? k[31:0] : m2[1] ? sx[31:0] : sr[31:0];
  assign in[127:96] = m3 ? sr[63:32] : k[63:32];

  // ============================================================ the quad put together , the header's , out
  logic [127:0] hd, hh;
  logic        hdv, fl, tk, hs_v, ld;
  logic [5:0]  hdq, hs_q, hs_s;
  logic [1:0]  hde, hs_we;
  logic [2:0]  pf;          // jobs whose planes are out
  logic [3:0]  hj;          // the header's job
  logic [2:0]  hs;
  // (a prim's end comes 1 clock after its last b1)
  assign fl   = hdv && (f[11] || (en != 0 && iq != hdq));
  assign tk   = hs_v && !fl;
  assign sl_a = pf;
  always_ff @(posedge clk)
    if (rst) begin
      hdv <= 1'b0;
      pf  <= '0;
      o_v <= 1'b0;
    end else if (ce) begin
      hdv <= en != 0 || (hdv && !fl);
      if (f[11]) pf <= pf + 3'd1;
      o_v <= fl || tk;
    end
  always_ff @(posedge clk)
    if (ce) begin
      for (int i = 0; i < 4; i++) if (en[i]) hd[32*i+:32] <= in[32*i+:32];
      if (en != 0) begin
        hdq <= iq;
        hde <= {en[3] || en[2], en[1] || en[0]} | (hdv && !fl ? hde : 2'd0);
      end
      o_d    <= fl ? hd : hh;
      o_q    <= fl ? hdq : hs_q;
      o_we   <= fl ? hde : hs_we;
      o_slot <= fl ? sl_d : hs_s;
      o_last <= f[11];
    end

  // the header: pairs 0 (quad 0) , 1 2 , 3 4 , then w/ the prim's end tk and pair 5
  logic [31:0] h0, h1;
  assign {h1, h0} = h_d;
  assign h_a = {hj[1:0], hs == 3'd6 ? 3'd5 : hs};
  assign ld  = (!hs_v || tk) && hw != hj && (hs < 3'd5 || ed);
  assign ep  = ld && hs == 3'd6;
  assign h_done = ep && ce;
  always_ff @(posedge clk)
    if (rst) begin
      hs   <= '0;
      hj   <= '0;
      hs_v <= 1'b0;
    end else if (ce) begin
      if (ld) hs <= hs == 3'd6 ? 3'd0 : hs + 3'd1;
      if (ep) hj <= hj + 4'd1;
      if (ld) hs_v <= hs == 3'd0 || hs == 3'd2 || hs == 3'd4 || hs == 3'd6 || (hs == 3'd5 && h1[3:0] != 0);
      else if (tk) hs_v <= 1'b0;
    end
  always_ff @(posedge clk)
    if (ce && ld) begin
      hs_we <= hs == 3'd5 ? 2'b10 : 2'b11;
      hs_q  <= hs == 3'd0 ? 6'd0 : hs <= 3'd2 ? 6'd1 : hs <= 3'd4 ? 6'd2 : hs == 3'd5 ? 6'd11 : 6'd3;
      if (hs == 3'd0) hs_s <= h0[15:10];
      case (hs)
        3'd0: hh <= {22'd0, h1[25:16], 22'd0, h1[9:0], 22'd0, h0[25:16], 22'd0, h0[9:0]};
        3'd1, 3'd3: hh[63:0] <= h_d;
        3'd2, 3'd4: hh[127:64] <= h_d;
        3'd5: hh[127:64] <= e_d[63:0];
        // pair 5: dy[2] , {tz , bias 3 , st 15 , nc 2 , nt 4} ; tz : coordinate 0 is TC0 (the entry has none)
        default: hh <= {8'd0, e_d[79:65], e_d[64] | h1[24], 2'd0, h1[5:4], h1[3:0], 17'd0, h1[20:6], 29'd0, h1[23:21], h0};
      endcase
    end
endmodule
