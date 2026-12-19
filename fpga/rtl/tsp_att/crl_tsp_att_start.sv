// crl_tsp_att_start: tsp_att's start unit, a prim's planes at the first quad of a tile (mdl_att_start: pl_start,
// pl_ofs), into a context of the plane stores. A job is (prim, context, tile). It reads the record from the setup store
// (RTL.md 4.1, gx_prim layout): the header (word quad 0: the bbox, 3: the flags), then each plane's words, two word
// quads a plane (a plane is 2-6 words at any word offset), one plane every 2 clocks:
//   z (words 16-21: k, sx, sy s64) -> dx, dy, dx + dy, the 4 pixel offsets (bits 45-14), v (43 bits)
//   colour c, component k (22 + 12 c + 3 k: k, sx, sy s32) -> the same at 27 bits, offsets bits 29-14
//   tk (46, 47), the shifts of the coordinates
//   texcoord t, plane j (48 + 18 t + 6 j: s, t, q; TCA coordinates have no q, TC0 ones no planes) -> v (44 bits),
//     3 sx, 3 sy and their sum mod 2^58 (the steps are their low 44 bits, pl_ofs_t's offsets their bits 57-12)
// v = k >> 3 + sx 3i + sy 3j: one crl_tsp_att_smul (dsp), sx in one clock, sy in the next. The low 3 bits of k (the
// planes' lo) never reach an output bit (every offset's low 14 bits are 0), so they are not kept. Each value is
// written to its store when it is made (steps at m2, offsets at m3, v and a texcoord's word at m4), then the
// context's meta word (mw_*) and done. Jobs overlap: the next job's header is read as soon as the last plane's reads
// are out (the planes in the pipe carry their context, the meta word is taken with the last one), so a job is
// 2 clocks a plane + about 5 (the header and PR_LAT), its planes' writes done about 6 clocks after its last read.
// after polly2-rtl polly2-core/rtl/setup/tsp_setup_stream.sv (planes streamed through shared product units, one
// plane every 2 clocks); the arithmetic is mdl_pl.cpp's integers.
(* multstyle = "logic" *)
module crl_tsp_att_start #(
  parameter  int NTC    = 8,
  parameter  int CTX    = 8,
  parameter  int PR_LAT = 2,
  parameter  int TYW    = 5,
  localparam int CW     = $clog2(CTX),
  localparam int TW     = $clog2(NTC)
) (
  input  logic          clk,
  input  logic          rst,
  // jobs
  input  logic          j_v,
  output logic          j_rdy,
  input  logic [5:0]    j_prim,
  input  logic [CW-1:0] j_ctx,
  input  logic [4+TYW:0] j_tile,
  // setup store
  output logic          pr_re,
  output logic [5:0]    pr_slot,
  output logic [5:0]    pr_q,
  input  logic [127:0]  pr_d,
  // z / colour planes: p 0 z, 1 + 4 c + k colour c component k; e {dxy, dy, dx} 43 bits each (colours: the low 27),
  // o the offsets {o3, o2, o1, o0}, bits 45-14 (colours: the low 16 of each, bits 29-14), v 43 bits (colours 27);
  // each w/ its context
  output logic          ew_v,
  output logic          ow_v,
  output logic          vw_v,
  output logic [3:0]    ew_p,
  output logic [3:0]    ow_p,
  output logic [3:0]    vw_p,
  output logic [CW-1:0] ew_ctx,
  output logic [CW-1:0] ow_ctx,
  output logic [CW-1:0] vw_ctx,
  output logic [128:0]  ew_d,
  output logic [127:0]  ow_d,
  output logic [42:0]   vw_d,
  // texcoord planes: address {ctx, t, j} (j: s t q), the steps {3 (sx + sy), 3 sy, 3 sx} mod 2^58 (at m2) and v
  // (44 bits, at m4)
  output logic          tw_v,
  output logic [CW+TW+1:0] tw_a,
  output logic [173:0]  tw_d,
  output logic          tv_v,
  output logic [CW+TW+1:0] tv_a,
  output logic [43:0]   tv_d,
  // the context's meta word {tk_t, tk_s, tca, tc0, ntex, ncol}
  output logic          mw_v,
  output logic [CW-1:0] mw_ctx,
  output logic [85:0]   mw_d,
  output logic          dn_v,
  output logic [CW-1:0] dn_ctx
);
  localparam logic [1:0] K_Z = 2'd0, K_C = 2'd1, K_TK = 2'd2, K_T = 2'd3;

  // ------------------------------------------------------------------------------------------------ jobs
  logic          jf_v, jf_pop, jf_full;
  logic [10+TYW+CW:0] jf_q;

  crl_fifo #(.W(11 + TYW + CW), .LG(2)) jf (
    .clk, .rst, .push(j_v && j_rdy), .d({j_prim, j_ctx, j_tile}), .full(jf_full), .pop(jf_pop), .v(jf_v), .q(jf_q)
  );
  assign j_rdy = !jf_full;

  // the job being read
  logic          busy;
  logic [5:0]    prim;
  logic [CW-1:0] ctx;
  logic [4+TYW:0] tile;

  // header: the flags decoded, 3i 3j
  logic          hdr_ok;
  logic [1:0]    ncol;
  logic [3:0]    ntex;
  logic [7:0]    tc0, tca;
  logic [10:0]   i3, j3;
  logic [31:0]   tk_s, tk_t;

  // ------------------------------------------------------------------------------------------------ the walker
  // ws: 0 idle, 1 header q0, 2 header q3, 3 a plane's first quad, 4 its second
  logic [2:0] ws;
  logic [1:0] pk;
  logic [2:0] pa;
  logic [1:0] pb;
  logic [7:0] pw;

  function automatic logic [7:0] pword(input logic [1:0] k, input logic [2:0] a, input logic [1:0] b);
    case (k)
      K_Z:     return 8'd16;
      K_C:     return 8'd22 + 8'd12 * 8'(a) + 8'd3 * 8'(b);
      K_TK:    return 8'd46;
      default: return 8'd48 + 8'd18 * 8'(a) + 8'd6 * 8'(b);
    endcase
  endfunction

  // the live coordinates (t < ntex, not TC0) from t0 on
  logic [7:0] live;

  // fl[a]: the first live coordinate from a on (8: none), from the header's live a clock later
  logic [3:0] fl [9];
  always_ff @(posedge clk) begin
    fl[8] <= 4'd8;
    for (int a = 7; a >= 0; a--) begin
      fl[a] <= 4'd8;
      for (int t = 7; t >= 0; t--)
        if (t >= a && live[t]) fl[a] <= 4'(t);
    end
  end

  // the plane after (pk, pa, pb): nk / na / nb, nend
  logic [1:0] nk;
  logic [2:0] na;
  logic [1:0] nb;
  logic       nend;
  logic [3:0] ft;
  logic [1:0] rn_k;
  logic [2:0] rn_a;
  logic [1:0] rn_b;
  logic       rn_end, hdr_okd;
  always_comb begin
    nk   = pk;
    na   = pa;
    nb   = pb;
    nend = 1'b0;
    ft   = pk == K_T ? fl[4'(pa)+4'd1] : fl[0];
    case (pk)
      K_Z, K_C:
        if (pk == K_C && pb != 2'd3) nb = pb + 2'd1;
        else if (pk == K_Z ? ncol != 2'd0 : ncol == 2'd2 && pa == 3'd0) begin
          nk = K_C;
          na = pk == K_Z ? 3'd0 : 3'd1;
          nb = 2'd0;
        end else if (ntex != 4'd0) nk = K_TK;
        else nend = 1'b1;
      default:
        if (pk == K_T && pb != (tca[pa] ? 2'd1 : 2'd2)) nb = pb + 2'd1;
        else if (ft[3]) nend = 1'b1;
        else begin
          nk = K_T;
          na = ft[2:0];
          nb = 2'd0;
        end
    endcase
  end

  // reads in flight: what each one is (1 q0, 2 q3, 3 a plane's first quad, 4 its second, 5 the second of the job's
  // last plane), and the plane of the second, its context
  typedef struct packed {
    logic [2:0]    t;
    logic [1:0]    k;
    logic [2:0]    a;
    logic [1:0]    b;
    logic [1:0]    o;
    logic [CW-1:0] c;
  } rtag_t;
  rtag_t rt, rq [PR_LAT];

  always_comb begin
    pr_re   = 1'b0;
    pr_slot = prim;
    pr_q    = 6'd0;
    rt      = '0;
    jf_pop  = 1'b0;
    case (ws)
      3'd1: begin
        pr_re = 1'b1;
        rt.t  = 3'd1;
      end
      3'd2: begin
        pr_re = 1'b1;
        pr_q  = 6'd3;
        rt.t  = 3'd2;
      end
      3'd3: begin
        pr_re = 1'b1;
        pr_q  = pw[7:2];
        rt.t  = 3'd3;
      end
      3'd4:
        if (hdr_okd) begin
          pr_re = 1'b1;
          pr_q  = pw[7:2] + 6'd1;
          rt    = '{t: 3'd4, k: pk, a: pa, b: pb, o: pw[1:0], c: ctx};
          if (rn_end) rt.t = 3'd5;
        end
      default: ;
    endcase
    if (ws == 3'd0 && !busy) jf_pop = jf_v;
  end

  always_ff @(posedge clk) begin
    if (rst) begin
      ws   <= 3'd0;
      busy <= 1'b0;
    end else begin
      case (ws)
        3'd0:
          if (jf_pop) begin
            busy <= 1'b1;
            ws   <= 3'd1;
          end
        3'd1: ws <= 3'd2;
        3'd2: begin
          ws <= 3'd3;
          pk <= K_Z;
          pa <= 3'd0;
          pb <= 2'd0;
          pw <= 8'd16;
        end
        3'd3: ws <= 3'd4;
        3'd4:
          if (hdr_okd) begin
            // the second read of the last plane also ends the job: the next one's header is read now
            if (rn_end) begin
              ws   <= 3'd0;
              busy <= 1'b0;
            end else begin
              ws <= 3'd3;
              pk <= rn_k;
              pa <= rn_a;
              pb <= rn_b;
              pw <= pword(rn_k, rn_a, rn_b);
            end
          end
        default: ;
      endcase
    end
    if (jf_pop) {prim, ctx, tile} <= jf_q;
    // the next plane a clock ahead (state 3 comes first); the header a clock after it is in
    {rn_k, rn_a, rn_b, rn_end} <= {nk, na, nb, nend};
    hdr_okd <= hdr_ok && !jf_pop;
  end

  // the read pipe: the tag PR_LAT clocks later, with the data
  always_ff @(posedge clk) begin
    if (rst) for (int i = 0; i < PR_LAT; i++) rq[i] <= '0;
    else begin
      rq[0] <= pr_re ? rt : '0;
      for (int i = 1; i < PR_LAT; i++) rq[i] <= rq[i-1];
    end
  end

  rtag_t       ra;
  logic [127:0] wa;
  logic [255:0] win;
  logic [31:0]  pwd [6];
  assign ra  = rq[PR_LAT-1];
  assign win = {pr_d, wa};
  // the plane's words from offset o (a plane of 6 words is at an even offset: o + n < 8 for every word used; only a
  // colour plane's 3 words come from an odd one)
  always_comb
    for (int n = 0; n < 6; n++) pwd[n] = win[3'(32'(n < 3 ? ra.o : {ra.o[1], 1'b0}) + n) * 32 +: 32];

  // header decode
  logic [11:0] ii, jj;
  assign ii = {3'd0, tile[4:0], 4'd0} - pr_d[12:1];
  assign jj = {(8 - TYW)'(0), tile[4+TYW:5], 4'd0} - pr_d[44:33];
  always_ff @(posedge clk) begin
    if (rst) hdr_ok <= 1'b0;
    else if (jf_pop) hdr_ok <= 1'b0;
    else if (ra.t == 3'd2) hdr_ok <= 1'b1;
    if (ra.t == 3'd1) begin
      i3 <= 11'(ii + {ii[10:0], 1'b0});
      j3 <= 11'(jj + {jj[10:0], 1'b0});
    end
    if (ra.t == 3'd2) begin
      ncol <= pr_d[101:100] > 2'd2 ? 2'd2 : pr_d[101:100];
      ntex <= pr_d[99:96] > 4'(NTC) ? 4'(NTC) : pr_d[99:96];
      tc0  <= pr_d[111:104];
      tca  <= pr_d[119:112];
      for (int t = 0; t < 8; t++)
        live[t] <= 4'(t) < (pr_d[99:96] > 4'(NTC) ? 4'(NTC) : pr_d[99:96]) && !pr_d[104+t];
    end
    if (ra.t == 3'd3) wa <= pr_d;
  end

  // ------------------------------------------------------------------------------------------------ the plane math
  // m0: the plane's words (one plane every 2 clocks at most) w/ its context, 3i, 3j; the stage names are where a value
  // is seen. lst: the job's last plane: the meta word is taken w/ it (its header and tk), written and done when it
  // leaves the pipe. tk comes from its plane's words (the job's header clears it)
  logic          m0_v, m0_lst;
  logic [1:0]    m0_k;
  logic [2:0]    m0_a;
  logic [1:0]    m0_b;
  logic [CW-1:0] m0_ctx;
  logic [10:0]   m0_i3, m0_j3;
  logic [63:0]   m0_kk, m0_sx, m0_sy;
  logic [85:0]   mt;
  always_ff @(posedge clk) begin
    if (rst) m0_v <= 1'b0;
    else m0_v <= ra.t == 3'd4 || ra.t == 3'd5;
    m0_lst <= ra.t == 3'd5;
    m0_k   <= ra.k;
    m0_a   <= ra.a;
    m0_b   <= ra.b;
    m0_ctx <= ra.c;
    m0_i3  <= i3;
    m0_j3  <= j3;
    if (ra.k == K_C) begin
      m0_kk <= {{32{pwd[0][31]}}, pwd[0]};
      m0_sx <= {{32{pwd[1][31]}}, pwd[1]};
      m0_sy <= {{32{pwd[2][31]}}, pwd[2]};
    end else begin
      m0_kk <= {pwd[1], pwd[0]};
      m0_sx <= {pwd[3], pwd[2]};
      m0_sy <= {pwd[5], pwd[4]};
    end
    if (ra.t == 3'd2) begin
      tk_s <= 32'd0;
      tk_t <= 32'd0;
    end else if ((ra.t == 3'd4 || ra.t == 3'd5) && ra.k == K_TK) begin
      tk_s <= pwd[0];
      tk_t <= pwd[1];
    end
    if (m0_v && m0_lst) mt <= {tk_t, tk_s, tca, tc0, ntex, ncol};
  end

  // the offsets' x and y: 6 (s & ~(2^c - 1)), c 10 (z) / 11 (colours)
  function automatic logic [45:0] six(input logic [63:0] s, input logic [1:0] k);
    logic [45:0] u;
    u = {s[45:11], k == K_Z ? s[10] : 1'b0, 10'd0};
    return {u[43:0], 2'd0} + {u[44:0], 1'b0};
  endfunction

  // plo + phi << 26 , mod 2^44
  function automatic logic [43:0] comb(input logic signed [37:0] lo, input logic [17:0] hi);
    return 44'({{6{lo[37]}}, lo}) + {hi, 26'd0};
  endfunction

  logic signed [37:0] plo;
  logic [17:0]        phi;
  logic               m1_v, m2_v, m3_v, m4_v, m1_lst, m2_lst, m3_lst, m4_lst;
  logic [1:0]         m1_k, m2_k, m3_k, m4_k;
  logic [3:0]         m1_p, m2_p, m3_p, m4_p;
  logic [4:0]         m1_ab, m2_ab, m3_ab, m4_ab;
  logic [CW-1:0]      m1_ctx, m2_ctx, m3_ctx, m4_ctx;
  logic [10:0]        m1_j3;
  logic [43:0]        m1_kk, m2_kk, m1_sy, m2_px, m3_vv, m3_py, m4_vv;
  logic [57:0]        m1_dx, m1_dy, m2_dx, m2_dy, m2_dxy;
  logic [45:0]        m1_x, m1_y, m2_a, m2_b;
  logic [127:0]       m3_o;

  // sx 3i at m0, sy 3j at m1: the products are seen at m1 and m2
  crl_tsp_att_smul sm (
    .clk, .ce(1'b1), .a(m0_v ? m0_sx[43:0] : m1_sy), .b(m0_v ? m0_i3 : m1_j3), .plo, .phi
  );

  always_ff @(posedge clk) begin
    if (rst) {m1_v, m2_v, m3_v, m4_v} <= '0;
    else {m1_v, m2_v, m3_v, m4_v} <= {m0_v, m1_v, m2_v, m3_v};
    {m1_lst, m2_lst, m3_lst, m4_lst} <= {m0_lst, m1_lst, m2_lst, m3_lst};
    {m1_k, m2_k, m3_k, m4_k}         <= {m0_k, m1_k, m2_k, m3_k};
    {m1_ctx, m2_ctx, m3_ctx, m4_ctx} <= {m0_ctx, m1_ctx, m2_ctx, m3_ctx};
    {m1_ab, m2_ab, m3_ab, m4_ab}     <= {{m0_a, m0_b}, m1_ab, m2_ab, m3_ab};
    m1_p <= m0_k == K_Z ? 4'd0 : 4'd1 + {m0_a[1:0], m0_b};
    {m2_p, m3_p, m4_p} <= {m1_p, m2_p, m3_p};
    m1_j3 <= m0_j3;
    // k >> 3 , 3 sx , 3 sy (mod 2^58: a texcoord's offsets are their bits 57-12) , the offsets' x and y
    m1_kk <= m0_kk[46:3];
    m1_sy <= m0_sy[43:0];
    m1_dx <= m0_sx[57:0] + {m0_sx[56:0], 1'b0};
    m1_dy <= m0_sy[57:0] + {m0_sy[56:0], 1'b0};
    m1_x  <= six(m0_sx, m0_k);
    m1_y  <= six(m0_sy, m0_k);
    // dx + dy , x + y , x - y , the sx product
    m2_kk  <= m1_kk;
    m2_dx  <= m1_dx;
    m2_dy  <= m1_dy;
    m2_dxy <= m1_dx + m1_dy;
    m2_a   <= m1_x + m1_y;
    m2_b   <= m1_x - m1_y;
    m2_px  <= comb(plo, phi);
    // k >> 3 + sx 3i , the sy product ; the offsets {x + y , -x + y , x - y , -x - y} & ~0x3FFF
    m3_vv <= m2_kk + m2_px;
    m3_py <= comb(plo, phi);
    m3_o  <= {m2_a[45:14], 32'(46'd0 - m2_b >> 14), m2_b[45:14], 32'(46'd0 - m2_a >> 14)};
    // + sy 3j
    m4_vv <= m3_vv + m3_py;
  end

  // writes: each value as it is made, w/ its plane's context
  assign ew_v   = m2_v && (m2_k == K_Z || m2_k == K_C);
  assign ew_p   = m2_p;
  assign ew_ctx = m2_ctx;
  assign ew_d   = {m2_dxy[42:0], m2_dy[42:0], m2_dx[42:0]};
  assign ow_v   = m3_v && (m3_k == K_Z || m3_k == K_C);
  assign ow_p   = m3_p;
  assign ow_ctx = m3_ctx;
  assign ow_d   = m3_o;
  assign vw_v   = m4_v && (m4_k == K_Z || m4_k == K_C);
  assign vw_p   = m4_p;
  assign vw_ctx = m4_ctx;
  assign vw_d   = m4_vv[42:0];
  assign tw_v   = m2_v && m2_k == K_T;
  assign tw_a   = {m2_ctx, TW'(m2_ab[4:2]), m2_ab[1:0]};
  assign tw_d   = {m2_dxy, m2_dy, m2_dx};
  assign tv_v   = m4_v && m4_k == K_T;
  assign tv_a   = {m4_ctx, TW'(m4_ab[4:2]), m4_ab[1:0]};
  assign tv_d   = m4_vv;
  assign mw_v   = m4_v && m4_lst;
  assign mw_ctx = m4_ctx;
  assign mw_d   = mt;
  assign dn_v   = m4_v && m4_lst;
  assign dn_ctx = m4_ctx;
endmodule
