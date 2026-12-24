// crl_su_op: the planes' values (docs/fpga/SETUP.md 3): crl_su_rd's triples -> an entry a plane, the 3 vertices' 27 bit
// values and its place in the record, in 3 LUT RAMs written apart. A vertex value a clock through one 27x27: z , then s0 s1 s2
// t0 t1 t2 of a coordinate: c w >> 26 , or 27 when K < 14 , with c moved right to the triangle's K before; z takes the
// same way w/ w 2^25. The colours' 4 planes take a clock each, no product. W: by the largest exponent into w[] (25 bits and the sign). After t2
// the coordinate is kept (3 planes), kept w/o its q plane (TCA) or dropped (TC0). A prim ends w/ an entry of its tk and
// flags. Colours are bits 16-23 of an entry (their planes have 16 more fraction bits).
module crl_su_op (
  input  logic         clk,
  input  logic         rst,
  input  logic         m_v,
  input  logic [13:0]  m_d,
  output logic         m_pop,
  output logic [1:0]   t_v,
  input  logic [63:0]  t_d,
  // the entries: read combinationally at rp
  output logic [5:0]   wp,
  input  logic [5:0]   rp,
  output logic [9:0]   e_tag,    // kind 2 (0 z , 1 colour , 2 coordinate , 3 end) , the first word 8
  output logic [80:0]  e_d
);
  localparam logic [1:0] K_Z = 2'd0, K_C = 2'd1, K_W = 2'd2, K_T = 2'd3;
  // ============================================================ issue
  logic       last, hi, c1, col;
  logic [1:0] kd;
  logic [7:0] mx;
  logic [2:0] n;
  logic       room, en, en_e, dn;
  logic [5:0] occ;
  assign {last, kd, hi, c1, col, mx} = m_d;
  assign occ = wp - rp;
  assign en  = m_v && !en_e && (n != 0 || room);
  assign dn  = en && n == (kd == K_T ? 3'd5 : kd == K_C && col ? 3'd6 : 3'd2);
  assign m_pop = dn;
  assign t_v = n >= 3'd3 ? 2'(n - 3'd3) : n[1:0];
  always_ff @(posedge clk) begin
    room <= occ < 6'd16;
    if (rst) begin
      n    <= '0;
      en_e <= 1'b0;
    end else begin
      if (en) n <= dn ? 3'd0 : n + 3'd1;
      en_e <= dn && last;
    end
  end

  // ============================================================ s1 : the word , the colours
  logic        m1, w1, z1, t1, e1, k1, gz1;
  logic [1:0]  v1, j1;
  logic        c1_1;
  logic [31:0] d1, cr [3];
  logic [7:0]  x1;
  logic        up;
  assign up = kd == K_T ? n >= 3'd3 : hi;
  always_ff @(posedge clk) begin
    if (rst) {m1, w1, e1, k1} <= '0;
    else begin
      m1 <= en && (kd == K_Z || kd == K_T);
      w1 <= en && (kd == K_W || (kd == K_C && !c1 && n < 3'd3));
      k1 <= en && kd == K_C && n >= 3'd3;
      e1 <= en_e;
    end
    z1   <= kd == K_Z;
    t1   <= n >= 3'd3;
    v1   <= t_v;
    j1   <= 2'(n - 3'd3);
    c1_1 <= c1;
    d1   <= up || kd == K_Z ? t_d[63:32] : t_d[31:0];
    x1   <= kd == K_Z ? 8'd0 : kd == K_T ? {5'd0, n >= 3'd3 ? mx[2:0] : mx[7:5]} : mx;
    if (en && kd == K_C && n < 3'd3) cr[t_v] <= t_d[31:0];
  end
  assign gz1 = x1[2:0] == 0;

  // ============================================================ s2 : c by the triangle's K ; W's mantissa and its shift
  // z's bits 28-30 are 0 , so its shift is 0
  function automatic logic [2:0] h1(input logic [2:0] g);
    h1 = g == 0 ? 3'd1 : g;
  endfunction
  logic signed [26:0] ca;
  logic [2:0]         cs;
  logic signed [26:0] wm;
  assign cs = h1(x1[2:0]) - h1(d1[30:28]);
  assign ca = $signed(d1[26:0]) >>> cs;
  logic signed [25:0] w [3];
  logic signed [25:0] a2;
  logic [4:0]         s2;
  logic [7:0]         xd;
  logic               w2;
  logic [1:0]         vw2;
  assign wm = z1 ? 27'sh2000000 : 27'(w[v1]);
  assign xd = x1 - d1[30:23];
  always_ff @(posedge clk) begin
    // exponent 0: 0 , else (negative: the ones' complement) 1.23
    a2  <= d1[30:23] == 0 ? '0 : {d1[31], {1'b1, d1[22:0]} ^ {24{d1[31]}}, 1'b0};
    s2  <= xd > 8'd31 ? 5'd31 : xd[4:0];
    w2  <= !rst && w1;
    vw2 <= v1;
    if (w2) w[vw2] <= a2 >>> s2;
  end
  logic signed [53:0] p;
  crl_su_m27 #(.AW(27), .BW(27)) u_m (.clk, .ce(1'b1), .la(1'b1), .lb(1'b1), .a(ca), .b(wm), .p);

  // ============================================================ s3 the product's registers , s4 its value
  logic        m2, z2, t2, e2, gz2, m3, z3, t3, e3, gz3, m4, z4, t4, e4;
  logic [1:0]  v2, v3, v4;
  logic [3:0]  k2, k3, k4;
  logic signed [26:0] o4;
  always_ff @(posedge clk) begin
    if (rst) {m2, m3, m4, e2, e3, e4} <= '0;
    else {m2, m3, m4, e2, e3, e4} <= {m1, m2, m3, e1, e2, e3};
    {z2, t2, v2, gz2} <= {z1, t1, v1, gz1};
    {z3, t3, v3, gz3} <= {z2, t2, v2, gz2};
    {z4, t4, v4}      <= {z3, t3, v3};
    // K' : 14 - g , 8 for g 7
    k2 <= x1[2:0] == 3'd7 ? 4'd8 : 4'd14 - 4'(x1[2:0]);
    k3 <= k2;
    k4 <= k3;
    o4 <= gz3 ? p[52:26] : p[53:27];
  end

  // ============================================================ the entries
  logic        nz, nzn, eq, af, fin;
  logic [2:0]  ti;
  logic [31:0] tk0, tk1;
  logic [7:0]  tc0, tca;
  assign fin = m4 && !z4 && t4 && v4 == 2'd2;
  assign nzn = (nz && !(v4 == 0 && !t4)) || o4 != 0;
  always_ff @(posedge clk) begin
    eq <= w[0][25:1] == w[1][25:1] && w[0][25:1] == w[2][25:1] && !w[0][25];
    af <= w[0][24:4] == 21'h1FFFFF;
    if (m4 && !z4) nz <= nzn;
    if (rst || e4) begin
      ti  <= '0;
      tk0 <= '0;
      tk1 <= '0;
      tc0 <= '0;
      tca <= '0;
    end else begin
      if (m4 && !z4 && v4 == 2'd2) begin
        if (!t4) tk0[4*ti+:4] <= k4;
        else tk1[4*ti+:4] <= k4;
      end
      if (fin) begin
        ti <= ti + 3'd1;
        if (eq && !nzn) begin
          tc0[ti]       <= 1'b1;
          tk0[4*ti+:4]  <= '0;
          tk1[4*ti+:4]  <= '0;
        end else tca[ti] <= eq && af;
      end
    end
    if (rst) wp <= '0;
    else if (k1 || e4 || (m4 && z4 && v4 == 2'd2)) wp <= wp + 6'd1;
    else if (fin) wp <= wp + (eq && !nzn ? 6'd0 : eq && af ? 6'd2 : 6'd3);
  end

  // q goes w/ s , to the next vertex's RAM
  logic [80:0] ed;
  assign ed = {1'b0, tca, tc0, tk1, tk0};
  logic [7:0] tw, cw;
  logic [9:0] tag;
  logic       q0;
  assign q0 = m4 && !z4 && !t4 && v4 == 2'd2;
  assign tw = 8'd48 + 8'({ti, 4'd0}) + 8'({ti, 1'b0}) + (q0 ? 8'd12 : t4 ? 8'd6 : 8'd0);
  assign cw = (c1_1 ? 8'd34 : 8'd22) + 8'({j1, 1'b0}) + 8'(j1);
  always_comb begin
    if (k1) tag = {2'd1, cw};
    else if (e4) tag = 10'h300;
    else if (z4) tag = {2'd0, 8'd16};
    else tag = {2'd2, tw};
  end
  logic [9:0] tag_u [3];
  genvar gv_i;
  generate
  for (gv_i = 0; gv_i < 3; gv_i++) begin : g_b
    logic        qw, we;
    logic [4:0]  wa;
    logic [26:0] wd;
    assign qw = m4 && !z4 && !t4 && v4 == 2'((gv_i + 2) % 3);
    assign we = k1 || e4 || qw || (m4 && v4 == 2'(gv_i));
    assign wa = wp[4:0] + (qw ? 5'd2 : m4 && !z4 && t4 ? 5'd1 : 5'd0);
    assign wd = k1 ? {3'd0, cr[gv_i][8*j1+:8], 16'd0} : e4 ? ed[27*gv_i+:27] : qw ? 27'($signed(w[gv_i][25:1])) : o4;
    if (gv_i == 0) begin : g_t
      crl_mlab #(.W(37)) u_r (.clk, .we, .wa, .wd({tag, wd}), .ra(rp[4:0]), .rd({tag_u[0], e_d[26:0]}));
    end else begin : g_n
      crl_mlab #(.W(27)) u_r (.clk, .we, .wa, .wd, .ra(rp[4:0]), .rd(e_d[27*gv_i+:27]));
      assign tag_u[gv_i] = '0;
    end
  end
  endgenerate
  assign e_tag = tag_u[0];
endmodule
