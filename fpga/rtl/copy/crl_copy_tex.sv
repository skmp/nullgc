// crl_copy_tex: the copy's texture blocks (docs/fpga/RTL.md 6.11; mdl_copy.cpp copy_tex, tex_px). A 16 x 16 grid tile
// holds whole blocks (block rows of 4, 8 or 16 grid rows, aligned), so once the walker has left a tile in the ring the
// engine writes the tile's blocks, block row by block row (rows < nr, the rows in RAM), each a 32-byte line (RGBA8:
// AR then GB, 64 bytes) of 8 groups in phys order: per group the output pixel pairs of its bytes (copy_tex's switch,
// formats 0-7), each a ring read (the box filter: 4 reads, (a + b + c + d) >> 2 a byte). The model writes 16-pixel
// output strips; w/ the box filter an output strip is 2 grid strips, so when rows overlap (stg: stride < nbx bsz) the
// left half goes to the staging area (EFB_BASE + 0x380000, block row r at 128 r) and the right half, per block row,
// first copies the left half's lines back (after the writes went out) then writes its own: the model's order.
module crl_copy_tex
  import crl_copy_pkg::*;
(
  input  logic         clk,
  input  logic         rst,
  input  cfg_t         cfg,
  input  logic         fwd,
  input  logic [8:0]   nr,
  input  logic         wq_idle,    // every write of the unit taken by the port
  input  logic         tt_v,
  input  logic [5:0]   tt_g,
  input  logic [6:0]   tt_ty,
  input  logic         tt_par,
  output logic         tt_done,
  output logic         busy,
  output logic         r_re,
  output logic [7:0]   r_ra,
  input  logic [31:0]  r_rde,
  input  logic [31:0]  r_rdo,
  output logic         rq_v,
  output logic [21:0]  rq_a,       // EFB offset
  output logic [5:0]   rq_n,
  input  logic         rq_ack,
  input  logic         fq_v,
  input  logic [127:0] fq_d,
  output logic         fq_pop,
  output logic         g_v,
  output logic [31:0]  g_d,
  output logic         g_last,
  output logic [25:0]  g_a,        // guest pa, or EFB offset (staging)
  output logic         g_guest,
  input  logic         g_rdy
);
  typedef enum logic [2:0] {T_IDLE, T_ROW, T_CBW, T_CBR, T_CBD, T_GEN, T_END} ts_t;
  ts_t         st;
  logic [5:0]  g;
  logic        par, sst, scb;
  logic [2:0]  bwg, bhg;           // log2 grid block width, height
  logic [4:0]  nbc, nbr, nbl;      // blocks in the tile's row, block rows, the left half's lines
  logic [4:0]  br, bc;             // block row, block (or the left line)
  logic        ln;                 // the block's line (RGBA8 GB)
  logic [8:0]  by0, bx0;
  logic [27:0] ra_t, ra;           // dst + by stride at the tile, at the row
  logic        cbi;                // copy back: the writes went out
  logic [2:0]  q;
  logic [1:0]  k, h4;
  logic [1:0]  pg;                 // pairs a group - 1
  logic        b4, b8, b64;
  logic [8:0]  by;
  logic [6:0]  bsz;
  always_comb begin
    b4  = cfg.tf == 3'd0;
    b8  = cfg.tf == 3'd1 || cfg.tf == 3'd2 || cfg.tf == 3'd7;
    b64 = cfg.b64;
    pg  = b4 ? 2'd3 : b8 ? 2'd1 : 2'd0;
    bsz = b64 ? 7'd64 : 7'd32;
    by  = by0 + 9'(br);
  end

  // the group's pixel pair k (block coordinates), its grid position in the tile, the ring read
  logic [2:0] qg;
  logic [3:0] oc, orr, gx, gy, gxa, gya;
  always_comb begin
    qg  = fwd ? q : 3'd7 - q;
    if (b4) begin
      orr = {1'b0, qg};
      oc  = {1'b0, k, 1'b0};
    end else if (b8) begin
      orr = {2'b0, qg[2:1]};
      oc  = {1'b0, qg[0], k[0], 1'b0};
    end else begin
      orr = {2'b0, qg[2:1]};
      oc  = {2'b0, qg[0], 1'b0};
    end
    gx  = 4'((({4'd0, bc} << cfg.bwl) + {5'd0, oc}) << cfg.half);
    gy  = 4'((({4'd0, br} << cfg.bhl) + {5'd0, orr}) << cfg.half);
    gxa = gx + (cfg.half && h4[1] ? 4'd2 : 4'd0);
    gya = gy + (cfg.half && h4[0] ? 4'd1 : 4'd0);
    r_ra = {par, gya, gxa[3:1]};
  end

  // the pipe: A (ring read) -> B (box) -> C (format, group) -> out
  logic        en, ra_v, a_last, b_v, b_last;
  logic        issue;
  logic [1:0]  a_h4;
  logic [1:0][31:0] bp;            // the output pair
  logic [3:0][9:0]  s0, s1;        // box sums, bytes of the even, odd output pixel
  logic [31:0] acc;
  logic        a_gl, b_gl;
  logic [25:0] a_la, b_la;         // the line's address, w/ the item
  logic        a_lg, b_lg, a_ln, b_ln;
  logic        ca_v;               // the copy back's word, beside stage A (a_gl, a_la are its line's)
  logic [31:0] ca_d;
  assign en    = !g_v || g_rdy;
  assign busy  = st != T_IDLE;
  assign issue = st == T_GEN && en;
  assign r_re  = issue;

  always_comb begin
    fq_pop = st == T_CBD && fq_v && en && q[1:0] == 2'd3;
  end

  // formats 3, 4, 5: a pixel's 16 bits
  function automatic logic [15:0] enc16(input logic [2:0] tf, input logic [31:0] p);
    logic [7:0] r, gn, b, a;
    {a, b, gn, r} = p;
    if (tf == 3'd3) return {a, r};
    else if (tf == 3'd4) return {r[7:3], gn[7:2], b[7:3]};
    else if (a >= 8'he0) return {1'b1, r[7:3], gn[7:3], b[7:3]};
    else return {1'b0, a[7:5], r[7:4], gn[7:4], b[7:4]};
  endfunction

  // format an output pair -> its bytes, guest order (byte 0 first), and how many
  logic [31:0] fb;
  logic [2:0]  fn;
  always_comb begin
    logic [7:0]  x0, x1, a0, a1;
    logic [15:0] v0, v1;
    x0 = bp[0][7:0];
    x1 = bp[1][7:0];
    a0 = bp[0][31:24];
    a1 = bp[1][31:24];
    v0 = '0;
    v1 = '0;
    fb = '0;
    fn = 3'd2;
    case (cfg.tf)
      3'd0: begin
        fb = {24'd0, x0[7:4], x1[7:4]};
        fn = 3'd1;
      end
      3'd1: fb = {16'd0, x1, x0};
      3'd2: fb = {16'd0, a1[7:4], x1[7:4], a0[7:4], x0[7:4]};
      3'd7: fb = {16'd0, a1, a0};
      3'd6: begin
        fn = 3'd4;
        fb = b_ln ? {bp[1][23:16], bp[1][15:8], bp[0][23:16], bp[0][15:8]} : {x1, a1, x0, a0};
      end
      default: begin
        fn = 3'd4;
        v0 = enc16(cfg.tf, bp[0]);
        v1 = enc16(cfg.tf, bp[1]);
        fb = {v1[7:0], v1[15:8], v0[7:0], v0[15:8]};
      end
    endcase
  end

  // the line's address (guest pa, or the staging offset): a row's lines are 32 bytes apart in every mode (RGBA8's
  // GB line at + 32, the copy back's left half ends where the row's own blocks start), so it is set at the row and
  // moves 32 a line
  logic [25:0] line_r, lrow;
  logic        line_g;
  always_comb begin
    logic [8:0] b0;
    b0   = scb ? bx0 - 9'(nbl >> b64) : bx0;
    lrow = sst ? {4'd0, 22'h380000 | {6'd0, by, 7'd0}} : 26'(ra) + 26'({b0, 5'd0} << b64);
  end
  assign line_g = !sst;

  always_ff @(posedge clk) begin
    if (rst) begin
      st      <= T_IDLE;
      tt_done <= 1'b0;
      rq_v    <= 1'b0;
      ra_v    <= 1'b0;
      ca_v    <= 1'b0;
      b_v     <= 1'b0;
      g_v     <= 1'b0;
    end else begin
      tt_done <= 1'b0;
      case (st)
        T_IDLE:
          if (tt_v) begin
            logic [10:0] rw, rh;
            g   <= tt_g;
            par <= tt_par;
            bwg <= {1'b0, cfg.bwl} + 3'(cfg.half);
            bhg <= {1'b0, cfg.bhl} + 3'(cfg.half);
            rw  = cfg.gw - {tt_g, 4'd0};
            rh  = cfg.gh - {tt_ty, 4'd0};
            nbc <= 5'((rw > 11'd16 ? 11'd16 : rw) >> ({1'b0, cfg.bwl} + 3'(cfg.half)));
            nbr <= 5'((rh > 11'd16 ? 11'd16 : rh) >> ({1'b0, cfg.bhl} + 3'(cfg.half)));
            nbl <= 5'((5'd16 >> ({1'b0, cfg.bwl} + 3'(cfg.half))) << b64);
            bx0 <= 9'({tt_g, 4'd0} >> ({1'b0, cfg.bwl} + 3'(cfg.half)));
            by0 <= 9'({tt_ty, 4'd0} >> ({1'b0, cfg.bhl} + 3'(cfg.half)));
            sst <= cfg.stg && !tt_g[0] && {tt_g, 4'd0} + 11'd16 < cfg.gw;
            scb <= cfg.stg && tt_g[0];
            if (tt_ty == 7'd0) begin
              ra_t <= {2'd0, cfg.dst};
              ra   <= {2'd0, cfg.dst};
            end else ra <= ra_t;
            br  <= '0;
            cbi <= 1'b0;
            st  <= T_ROW;
          end
        T_ROW:
          if (br == nbr || by >= nr) st <= T_END;
          else begin
            line_r <= lrow;
            bc <= '0;
            ln <= 1'b0;
            q  <= '0;
            k  <= '0;
            h4 <= '0;
            st <= scb ? T_CBW : T_GEN;
          end
        T_CBW:
          // the left half's staging writes taken, then its lines
          if (cbi || wq_idle) begin
            cbi  <= 1'b1;
            rq_v <= 1'b1;
            rq_a <= 22'h380000 | {6'd0, by, 7'd0} | {12'd0, bc, 5'd0};
            rq_n <= 6'd2;
            st   <= T_CBR;
          end
        T_CBR:
          if (rq_ack) begin
            rq_v <= 1'b0;
            st   <= T_CBD;
            q    <= '0;
          end
        T_CBD:
          if (fq_v && en) begin
            q <= q + 3'd1;
            if (q == 3'd7) begin
              line_r <= line_r + 26'd32;
              if (bc + 5'd1 == nbl) begin
                bc <= '0;
                st <= T_GEN;
                q  <= '0;
              end else begin
                bc <= bc + 5'd1;
                st <= T_CBW;
              end
            end
          end
        T_GEN:
          if (issue) begin
            if (!cfg.half || h4 == 2'd3) begin
              h4 <= '0;
              if (k == pg) begin
                k <= '0;
                q <= q + 3'd1;
                if (q == 3'd7) begin
                  line_r <= line_r + 26'd32;
                  if (b64 && !ln) ln <= 1'b1;
                  else begin
                    ln <= 1'b0;
                    if (bc + 5'd1 == nbc) begin
                      br <= br + 5'd1;
                      ra <= ra + 28'(cfg.stride);
                      st <= T_ROW;
                    end else bc <= bc + 5'd1;
                  end
                end
              end else k <= k + 2'd1;
            end else h4 <= h4 + 2'd1;
          end
        T_END:
          if (!ra_v && !b_v && !g_v) begin
            st      <= T_IDLE;
            tt_done <= 1'b1;
            ra_t    <= ra_t + (28'(cfg.stride) << (3'd4 - bhg));
          end
        default: st <= T_IDLE;
      endcase
      // the pipe's valids
      if (en) begin
        ra_v <= issue;
        ca_v <= st == T_CBD && fq_v;
        b_v  <= ra_v && (!cfg.half || a_h4 == 2'd3);
        g_v  <= (b_v && b_last) || ca_v;
      end
    end
  end

  // A -> B: the read's flags; B: the box sums; C: the group
  always_ff @(posedge clk)
    if (en) begin
      a_h4   <= h4;
      a_last <= k == pg;
      a_gl   <= q == 3'd7;
      a_la   <= line_r;
      a_lg   <= line_g;
      a_ln   <= ln;
      ca_d   <= fq_d[32 * q[1:0] +: 32];
      if (ra_v) begin
        if (!cfg.half) begin
          bp     <= {r_rdo, r_rde};
          b_last <= a_last;
          b_gl   <= a_gl;
          b_la   <= a_la;
          b_lg   <= a_lg;
          b_ln   <= a_ln;
        end else begin
          for (int c = 0; c < 4; c++) begin
            logic [9:0] sum;
            sum = 10'(r_rde[8 * c +: 8]) + 10'(r_rdo[8 * c +: 8]);
            if (!a_h4[1]) begin
              s0[c] <= (a_h4[0] ? s0[c] : 10'd0) + sum;
              if (a_h4[0]) bp[0][8 * c +: 8] <= 8'((s0[c] + sum) >> 2);
            end else begin
              s1[c] <= (a_h4[0] ? s1[c] : 10'd0) + sum;
              if (a_h4[0]) bp[1][8 * c +: 8] <= 8'((s1[c] + sum) >> 2);
            end
          end
          b_last <= a_last;
          b_gl   <= a_gl;
          b_la   <= a_la;
          b_lg   <= a_lg;
          b_ln   <= a_ln;
        end
      end
      if (b_v) begin
        logic [31:0] a2;
        case (fn)
          3'd4: a2 = fb;
          3'd2: a2 = {fb[15:0], acc[31:16]};
          default: a2 = {fb[7:0], acc[31:8]};
        endcase
        acc <= a2;
        if (b_last) begin
          g_d     <= fwd ? a2 : {a2[7:0], a2[15:8], a2[23:16], a2[31:24]};
          g_last  <= b_gl;
          g_a     <= b_la;
          g_guest <= b_lg;
        end
      end
      if (ca_v) begin
        g_d     <= ca_d;
        g_last  <= a_gl;
        g_a     <= a_la;
        g_guest <= 1'b1;
      end
    end

`ifndef SYNTHESIS
  // the copy back's words and the ring's don't meet
  always_ff @(posedge clk)
    if (!rst && ca_v && ra_v) $error("crl_copy_tex: a word of the copy back and a ring read in stage A");
  always_ff @(posedge clk)
    if (!rst && ca_v && b_v && b_last) $error("crl_copy_tex: a word of the copy back and a group in stage C");
`endif
endmodule
