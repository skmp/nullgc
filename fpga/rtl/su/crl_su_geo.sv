// crl_su_geo: a triangle's edges and plane weights (docs/fpga/SETUP.md 3 , 5) from its positions, which come in 4 clocks (v0 v1
// v2 v0). A fixed pipeline of 20 clocks after the last one, no stalls: a job is let in (g_rdy) 12 clocks after the one before,
// when the header words of at most 3 others wait. t[n] is n clocks after the last position:
//   t0-t7   the edge vectors, the area, its sign and size, normalized to 1.24
//   t1-t6   the first quad's anchor less v0 (o: ox , oy), the edges' reference point
//   t5-t17  the 12 header words (e , dx , dy , the fill rule bits), a word a clock
//   t7-t15  1/area: gx_rcp_su, the table and one step
//   t14-t19 the 4 weights
// STRIPS: t starts 4 clocks later (the box , from the same positions , is there at t1 ; no more than 4 : v0 is held till t5 , when
// the next job's comes) . The box of a strip's or list's prim: min and max of the 3 positions, floor((min + 5) / 12) and
// floor((max - 6) / 12) (x and y in the 2 halves of a DSP block, min then max), less the scissor offset, cut by the scissor, which the
// job has in the box's place. b_err: it is empty or not in the job's tile. Any other prim keeps the job's box.
module crl_su_geo #(
  parameter int STRIPS = 0
) (
  input  logic         clk,
  input  logic         rst,
  output logic         g_rdy,
  input  logic         g_st,
  input  logic         g_v,
  input  logic [1:0]   g_i,
  input  logic [31:0]  g_xy,
  output logic [2:0]   cx_a,
  input  logic [98:0]  cx_d,
  // the header words, in pairs: job (mod 4) , pair 0-5
  output logic [3:0]   hw,       // jobs written
  input  logic         h_done,
  input  logic [4:0]   h_a,
  output logic [63:0]  h_d,
  // the weights and the anchor: job , axis
  output logic [3:0]   wj,       // jobs written
  input  logic [3:0]   w_a,
  output logic [30:0]  w0_d,     // ex , w[2a]
  output logic [25:0]  w1_d,     // w[2a + 1]
  input  logic [3:0]   o_a,
  output logic [31:0]  o_d,      // v0 , anchor - v0
  output logic         b_err,
  output logic [24:0]  b_errd
);
  // ============================================================ entry
  logic [3:0]  sp;
  logic [2:0]  cr;
  logic [19:1] t;
  logic        t0;
  logic        g3;
  logic [39:0] xb;       // the box : y1 x1 y0 x0
  assign g3    = g_v && g_i == 2'd3;
  assign g_rdy = sp == 0 && !cr[2];
  always_ff @(posedge clk)
    if (rst) begin
      sp <= '0;
      cr <= '0;
      t  <= '0;
    end else begin
      sp <= g_st ? 4'd11 : sp == 0 ? 4'd0 : sp - 4'd1;
      cr <= cr + 3'(g_st) - 3'(h_done);
      t  <= {t[18:1], t0};
    end

  // ============================================================ the box
  generate
  if (STRIPS != 0) begin : g_box
    logic [4:1]         b;    // clocks after the last position
    logic               pv, p0;
    logic signed [15:0] cp [2], lo [2], hi [2];  // x , y
    logic signed [16:0] n [2];
    logic signed [34:0] p [2];
    logic signed [13:0] q [2];
    logic [9:0]         r [2], l [2];  // cut , the scissor's side it is cut by
    logic               lh, nx, nq, fa, ng, ex;
    logic [19:0]        bl, bh;
    assign t0 = b[4];
    assign xb = {bh, bl};
    assign cp[0] = px;
    assign cp[1] = py;
    always_ff @(posedge clk) begin
      b  <= rst ? '0 : {b[3:1], g3};
      pv <= !rst && g_v && !g3;
      p0 <= g_i == 0;
      for (int a = 0; a < 2; a++)
        if (pv) begin
          if (p0 || cp[a] < lo[a]) lo[a] <= cp[a];
          if (p0 || cp[a] > hi[a]) hi[a] <= cp[a];
        end
    end
    // b1 the min , b2 the max
    always_comb for (int a = 0; a < 2; a++) n[a] = b[1] ? 17'(lo[a]) + 17'sd5 : 17'(hi[a]) - 17'sd6;
    // 87382 / 2^20 : 1/12 , exact below 2^17
    crl_su_m18 #(.AW(17), .BW(18)) u_d (.clk, .ce(1'b1), .la0(1'b1), .lb0(1'b1), .la1(1'b1), .lb1(1'b1), .a0(n[0]), .a1(n[1]),
      .b0(18'd87382), .b1(18'd87382), .p0(p[0]), .p1(p[1]));
    // b3 , b4 : less the offset (the min's , the max's) ; b4 , b5 : cut
    assign nx = cx_d[98];
    always_comb
      for (int a = 0; a < 2; a++) r[a] = !nq || (q[a] < $signed({4'd0, l[a]})) != lh ? l[a] : q[a][9:0];
    logic b5, b6, b7;
    always_ff @(posedge clk) begin
      for (int a = 0; a < 2; a++) begin
        q[a] <= 14'(p[a] >>> 20) - $signed({3'd0, cx_d[40+10*a+:10], 1'b0});
        l[a] <= b[3] ? cx_d[10*a+:10] : cx_d[20+10*a+:10];
      end
      nq <= nx;
      lh <= b[4];
      {b7, b6, b5} <= rst ? 3'd0 : {b6, b5, b[4]};
      // (a min past 1023 or a max below 0 : no box , whatever the cut's 10 bits say)
      if (b[4]) begin
        bl <= {r[1], r[0]};
        fa <= !q[0][13] && q[0][12:10] != 0 || !q[1][13] && q[1][12:10] != 0;
      end
      if (b5) begin
        bh <= {r[1], r[0]};
        ng <= fa || q[0][13] || q[1][13];
      end
      // b6 : it has a pixel , in the tile
      ex <= ng || bh[9:0] < bl[9:0] || bh[19:10] < bl[19:10] || bl[9:5] > cx_d[92:88] || bh[9:5] < cx_d[92:88] ||
            bl[19:15] > cx_d[97:93] || bh[19:15] < cx_d[97:93];
      b_err <= !rst && b7 && ex && nx;
      if (b7) b_errd <= {cx_d[86:72], cx_d[97:88]};
    end
  end else begin : g_box
    assign t0     = g3;
    assign xb     = cx_d[39:0];
    assign b_err  = 1'b0;
    assign b_errd = '0;
  end
  endgenerate

  // ============================================================ edge vectors: 0 v1 -> v2 , 1 v0 -> v1 , 2 v2 -> v0 , y negated
  logic [15:0] px, py, ddx, ddy;
  logic        dv;
  logic [1:0]  di;
  logic [2:0]  jd, jc, je, jr;
  always_ff @(posedge clk) begin
    if (g_v) {py, px} <= g_xy;
    ddx <= g_xy[15:0] - px;
    ddy <= py - g_xy[31:16];
    di  <= g_i == 2'd1 ? 2'd1 : g_i == 2'd2 ? 2'd0 : 2'd2;
    dv  <= !rst && g_v && g_i != 0;
    if (rst) begin
      jd <= '0;
      jc <= '0;
      je <= '0;
      jr <= '0;
      hw <= '0;
      wj <= '0;
    end else begin
      if (t[1]) jd <= jd + 3'd1;
      if (t[8]) jc <= jc + 3'd1;
      if (t[14]) je <= je + 3'd1;
      if (t[17]) jr <= jr + 3'd1;
      if (t[17]) hw <= hw + 4'd1;
      if (t[19]) wj <= wj + 4'd1;
    end
  end
  logic [1:0]  ra, rb;
  logic [15:0] ax, ay, bx, by;
  crl_mlab #(.W(32)) u_da (.clk, .we(dv), .wa({jd, di}), .wd({ddy, ddx}), .ra({je, ra}), .rd({ay, ax}));
  crl_mlab #(.W(32)) u_db (.clk, .we(dv), .wa({jd, di}), .wd({ddy, ddx}), .ra({jr, rb}), .rd({by, bx}));

  // ============================================================ the area , normalized
  logic signed [31:0] a0, a1, area;
  logic               sg;
  logic [28:0]        am, an1, an;
  logic [4:0]         ex1, ex;
  crl_su_m18 u_a (.clk, .ce(1'b1), .la0(dv && di == 2'd1), .lb0(dv && di == 2'd2), .la1(dv && di == 2'd2),
    .lb1(dv && di == 2'd1), .a0(ddx), .b0(ddy), .a1(ddx), .b1(ddy), .p0(a0), .p1(a1));
  logic [28:0] sh16, sh8, sh4, sh2;
  assign sh16 = am[28:13] == 0 ? {am[12:0], 16'd0} : am;
  assign sh8  = sh16[28:21] == 0 ? {sh16[20:0], 8'd0} : sh16;
  assign sh4  = an1[28:25] == 0 ? {an1[24:0], 4'd0} : an1;
  assign sh2  = sh4[28:27] == 0 ? {sh4[26:0], 2'd0} : sh4;
  always_ff @(posedge clk) begin
    if (t[3]) area <= a0 - a1;
    sg  <= area[31];
    am  <= 29'((area ^ {32{area[31]}}) + 32'(area[31]));
    an1 <= sh8;
    ex1 <= 5'd28 - {am[28:13] == 0, sh16[28:21] == 0, 3'd0};
    an  <= sh2[28] ? sh2 : {sh2[27:0], 1'b0};
    ex  <= ex1 - {2'd0, an1[28:25] == 0, sh4[28:27] == 0, !sh2[28]};
  end

  // ============================================================ the anchor: 12 (x0 & ~1 + ofs) + 6 - v0
  logic [9:0]  cb, co;
  logic [10:0] cq;
  logic [12:0] c3;
  logic [15:0] cc, rp;
  assign cx_a = jc;
  // cx_d: x0 y0 x1 y1 (10 each) , ox / 2 , oy / 2 , slot 6 , nt 4 , nc 2 , st 15 , tz , (STRIPS) tx 5 , ty 5 , new
  assign cb   = t[2] ? xb[19:10] : xb[9:0];
  assign co   = t[2] ? cx_d[59:50] : cx_d[49:40];
  assign rp   = cc + ((t[4] ? xb[0] : xb[10]) ? 16'd12 : 16'd0);
  always_ff @(posedge clk) begin
    cq <= 11'(cb[9:1]) + 11'(co);
    c3 <= 13'(cq) + {1'b0, cq, 1'b0};
    cc <= {c3, 3'd6} - (t[3] ? px : py);
  end
  crl_mlab #(.W(32), .D(16)) u_o (.clk, .we(t[4] || t[5]), .wa({jc, t[5]}), .wd({t[5] ? py : px, cc}), .ra(o_a),
    .rd(o_d));

  // ============================================================ the header words
  // e = dx ry + dy rx for the edges 2 and 1 , the third the area less these
  logic signed [31:0] e0, e1, es, ea;
  crl_su_m18 u_e (.clk, .ce(1'b1), .la0(1'b1), .lb0(t[5]), .la1(1'b1), .lb1(t[4]), .a0(ax), .b0(rp), .a1(ay), .b1(rp),
    .p0(e0), .p1(e1));
  always_ff @(posedge clk) begin
    es <= e0 + e1;
    ea <= (t[8] ? area : ea) - es;
  end
  // reads of the edge vectors: 2 , 1 , then y and x of 0 1 2
  logic               rx, rx1, rx2, nz1, nz2, n1, n2;
  logic [1:0]         i1, i2;
  logic signed [15:0] nn;
  logic signed [20:0] n12;
  assign ra = t[5] ? 2'd2 : t[6] ? 2'd1 : t[9] || t[10] ? 2'd0 : t[11] || t[12] ? 2'd1 : 2'd2;
  assign rx = t[10] || t[12] || t[14];
  always_ff @(posedge clk) begin
    nn  <= rx ? ax : ay;
    i1  <= ra;
    rx1 <= rx;
    n1  <= |t[14:9];
    n12 <= {{3{nn[15]}}, nn, 2'd0} + {{2{nn[15]}}, nn, 3'd0};
    nz2 <= nz1;
    i2  <= i1;
    rx2 <= rx1;
    n2  <= n1;
  end
  assign nz1 = nn == 0;
  logic signed [31:0] wb, wv;
  logic [1:0]         wi, wk;
  logic [3:0]         wa;
  logic [31:0]        wd;
  logic [2:0]         bias;
  logic               yn, yz, bb;
  logic [21:0]        mt;     // tz , st , nc , nt
  logic               we;
  assign wb = t[8] || t[9] ? es : t[10] ? ea : 32'(n12);
  assign wv = (wb ^ {32{sg}}) + 32'(sg);
  assign wi = t[8] ? 2'd2 : t[9] ? 2'd1 : t[10] ? 2'd0 : i2;
  assign wk = wi == 0 || sg ? wi : 2'd3 - wi;
  // a pixel on the edge is out: dy > 0 (its word , -12 dy , < 0) , or dy 0 and dx <= 0
  assign bb = yn || (yz && (nz2 || wb[31] ^ sg));
  assign we = |t[17:6];
  always_comb begin
    if (t[6]) wa = 4'd0;
    else if (t[7]) wa = 4'd1;
    else if (t[17]) wa = 4'd11;
    else wa = (n2 ? (rx2 ? 4'd8 : 4'd5) : 4'd2) + 4'(wk);
    if (t[6]) wd = {6'd0, xb[19:10], cx_d[65:60], xb[9:0]};
    else if (t[7]) wd = {6'd0, xb[39:30], 6'd0, xb[29:20]};
    else if (t[17]) wd = {7'd0, mt[21], bias, mt[20:0]};
    else wd = wv;
  end
  always_ff @(posedge clk) begin
    if (t[7]) mt <= {cx_d[87], cx_d[86:72], cx_d[71:70], cx_d[69:66]};
    if (!rx2) begin
      yn <= (wb[31] ^ sg) && !nz2;
      yz <= nz2;
    end
    if (n2 && rx2) bias[wk] <= bb;
  end
  genvar gv_i;
  generate
  for (gv_i = 0; gv_i < 2; gv_i++) begin : g_h
    crl_mlab #(.W(32)) u_h (.clk, .we(we && wa[0] == 1'(gv_i)), .wa({hw[1:0], wa[3:1]}), .wd, .ra(h_a), .rd(h_d[32*gv_i+:32]));
  end
  endgenerate

  // ============================================================ 1/area: g the table's guess (15 bits) , m = g 2^10 + d g / 2^16
  function automatic logic [22:0] rom(input logic [5:0] i);
    case (i)
      6'd0: rom = {14'd16382, 9'd504};
      6'd1: rom = {14'd15878, 9'd488};
      6'd2: rom = {14'd15390, 9'd475};
      6'd3: rom = {14'd14915, 9'd460};
      6'd4: rom = {14'd14455, 9'd447};
      6'd5: rom = {14'd14008, 9'd434};
      6'd6: rom = {14'd13574, 9'd422};
      6'd7: rom = {14'd13152, 9'd410};
      6'd8: rom = {14'd12742, 9'd398};
      6'd9: rom = {14'd12344, 9'd390};
      6'd10: rom = {14'd11954, 9'd377};
      6'd11: rom = {14'd11577, 9'd368};
      6'd12: rom = {14'd11209, 9'd358};
      6'd13: rom = {14'd10851, 9'd350};
      6'd14: rom = {14'd10501, 9'd340};
      6'd15: rom = {14'd10161, 9'd332};
      6'd16: rom = {14'd9829, 9'd324};
      6'd17: rom = {14'd9505, 9'd314};
      6'd18: rom = {14'd9191, 9'd310};
      6'd19: rom = {14'd8881, 9'd300};
      6'd20: rom = {14'd8581, 9'd293};
      6'd21: rom = {14'd8288, 9'd288};
      6'd22: rom = {14'd8000, 9'd280};
      6'd23: rom = {14'd7720, 9'd273};
      6'd24: rom = {14'd7447, 9'd269};
      6'd25: rom = {14'd7178, 9'd262};
      6'd26: rom = {14'd6916, 9'd256};
      6'd27: rom = {14'd6660, 9'd250};
      6'd28: rom = {14'd6410, 9'd245};
      6'd29: rom = {14'd6165, 9'd239};
      6'd30: rom = {14'd5926, 9'd236};
      6'd31: rom = {14'd5690, 9'd230};
      6'd32: rom = {14'd5460, 9'd224};
      6'd33: rom = {14'd5236, 9'd221};
      6'd34: rom = {14'd5015, 9'd216};
      6'd35: rom = {14'd4799, 9'd212};
      6'd36: rom = {14'd4587, 9'd209};
      6'd37: rom = {14'd4378, 9'd202};
      6'd38: rom = {14'd4176, 9'd200};
      6'd39: rom = {14'd3976, 9'd196};
      6'd40: rom = {14'd3780, 9'd192};
      6'd41: rom = {14'd3588, 9'd188};
      6'd42: rom = {14'd3400, 9'd185};
      6'd43: rom = {14'd3215, 9'd181};
      6'd44: rom = {14'd3034, 9'd179};
      6'd45: rom = {14'd2855, 9'd175};
      6'd46: rom = {14'd2680, 9'd172};
      6'd47: rom = {14'd2508, 9'd168};
      6'd48: rom = {14'd2340, 9'd167};
      6'd49: rom = {14'd2173, 9'd162};
      6'd50: rom = {14'd2011, 9'd159};
      6'd51: rom = {14'd1852, 9'd159};
      6'd52: rom = {14'd1693, 9'd153};
      6'd53: rom = {14'd1540, 9'd152};
      6'd54: rom = {14'd1388, 9'd150};
      6'd55: rom = {14'd1238, 9'd146};
      6'd56: rom = {14'd1092, 9'd145};
      6'd57: rom = {14'd947, 9'd143};
      6'd58: rom = {14'd804, 9'd139};
      6'd59: rom = {14'd665, 9'd137};
      6'd60: rom = {14'd528, 9'd136};
      6'd61: rom = {14'd392, 9'd132};
      6'd62: rom = {14'd260, 9'd132};
      default: rom = {14'd128, 9'd128};
    endcase
  endfunction
  logic [13:0]        tb0;
  logic [8:0]         ts;
  logic [13:0]        tb1;
  logic [22:0]        gv;
  logic [14:0]        g;
  logic signed [29:0] sf, dg;
  logic signed [40:0] ag;
  logic [14:0]        d;
  logic [24:0]        m;
  assign {tb0, ts} = rom(an[27:22]);
  assign gv = {1'b1, tb1, 8'd0} - 23'(sf[16:0]);
  always_ff @(posedge clk) begin
    tb1 <= tb0;
    g   <= gv[22:8];
  end
  crl_su_m18 #(.AW(15), .BW(15), .A0U(1'b1), .B0U(1'b1), .B1U(1'b1)) u_g (.clk, .ce(1'b1), .la0(1'b1), .lb0(1'b1),
    .la1(1'b1), .lb1(1'b1), .a0(15'(ts)), .b0(15'(an[21:14])), .a1(d), .b1(g), .p0(sf), .p1(dg));
  crl_su_m27 #(.AW(25), .AU(1'b1), .BW(16)) u_r (.clk, .ce(1'b1), .la(1'b1), .lb(1'b1), .a(an[28:4]), .b({1'b0, g}),
    .p(ag));
  assign d = ~ag[27:13];
  assign m = {g, 10'd0} + 25'(dg >>> 16);

  // the weights: dy2 dy1 dx2 dx1 , by the area's sign , times m >> 15
  logic               s14, sn;
  logic [15:0]        wn;
  logic signed [40:0] wp;
  assign rb = t[14] || t[16] ? 2'd2 : 2'd1;
  assign wn = t[14] || t[15] ? by : bx;
  assign sn = t[14] ? sg : s14;
  always_ff @(posedge clk) if (t[14]) s14 <= sg;
  crl_su_m27 #(.AW(25), .AU(1'b1), .BW(16)) u_w (.clk, .ce(1'b1), .la(t[14]), .lb(1'b1), .a(m),
    .b((wn ^ {16{sn}}) + 16'(sn)), .p(wp));
  logic [2:0] jw;
  assign jw = wj[2:0];
  crl_mlab #(.W(31), .D(16)) u_w0 (.clk, .we(t[16] || t[18]), .wa({jw, t[18]}), .wd({ex, wp[40:15]}), .ra(w_a), .rd(w0_d));
  crl_mlab #(.W(26), .D(16)) u_w1 (.clk, .we(t[17] || t[19]), .wa({jw, t[19]}), .wd(wp[40:15]), .ra(w_a), .rd(w1_d));
endmodule
