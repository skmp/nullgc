// crl_board_vif: the VI's fetch side (docs/fpga/RTL.md 6.14), on clk: mem's master 0 (vi_*, RTL.md 4.11, through
// crl_core). A request (crl_board_vi's toggle, its payload stable by the time the toggle is seen) fetches a source
// line, w * 2 bytes of YUYV at VI_XFB + line * stride in guest RAM, as whole 32-byte guest lines (nl = (w + 15) / 16,
// 2 nl beats): GUEST_FWD 1 at guest_top + pa, GUEST_FWD 0 at guest_top - pa - 32 nl, the same phys range read
// upwards and stored reversed (beat j of 2 nl into slot 2 nl - 1 - j, its 16 bytes reversed), so the line buffer
// holds the line in guest order either way. The line's reads go out back to back (bursts of up to 32 beats, never
// across 4 KB; the buffer has room for all of them), then its beats come back in order and are written into the
// buffer, the last one toggles done_t (done_line: the line). The frame's first request (req_first; kept when its
// request is dropped for a newer one, so the frame restarts whatever line it asks for) samples VI_XFB, VI_STRIDE,
// guest_top, guest_fwd and the raster's frame width (crl_board_vi's w_frm, quasi-static, so the fetch and the window
// agree); the line's offset is the stride added once a line, a clock each, from the last line fetched (requests come
// in order; a line that never came, after an underrun, is stepped over, not lost). A request that comes while a line
// is fetched waits (the newest one; the buffer is the request's, req_buf). Also the VI's status crossings: the raster's
// line (stability filter; 480p's and 576p's raster counts half lines: halved here) and the underrun toggle.
// A switch of the output's mode resets the raster alone: a line being fetched ends as always, the request toggle's fall is
// one request more (a line nobody shows), and the raster drops what it was told so far at its first frame's latch.
// VI_XFB's bits 0-1 (alternating fields: on, the lower field) are sampled w/ the address: scan, crl_board_vi's.
// The address: xfb, or in 15 kHz (field: the raster's fl, 0 else; it moves two lines before the first request at the latest) xfl for the lower field.
// A band request (req_band, crl_board_vi's stats band) fetches its line at band + line * 1280 phys, 80 beats forward
// (no guest translation, no stride stepping: the XFB's offset is left as it was), done w/ done_band.
// After polly2-rtl polly2-de10nano/rtl/spg.sv (the fetch FSM, the toggle crossings).
module crl_board_vif (
  input  logic         clk,
  input  logic         rst,
  // the raster (clk_hdmi)
  input  logic         req_t,
  input  logic [9:0]   req_line,
  input  logic         req_first,
  input  logic         req_band,
  input  logic         req_buf,
  output logic         done_t,
  output logic [9:0]   done_line,
  output logic         done_band,
  input  logic         urun_t,
  input  logic [10:0]  line_h,
  input  logic         mode,     // all but 1080p (static but while the raster is in reset)
  input  logic         field_h,
  output logic         field,
  output logic         urun,     // a pulse: an underrun
  output logic [10:0]  line,
  output logic [1:0]   scan,     // the frame's (xfb bits 0-1)
  // registers
  input  logic [31:0]  xfb,
  input  logic [31:5]  xfl,
  input  logic [15:0]  stride,
  input  logic [9:0]   w,        // crl_board_vi's w_frm
  input  logic [31:0]  guest_top,
  input  logic         guest_fwd,
  input  logic [31:0]  band,
  // master 0
  output logic         vi_rd,
  output logic [31:0]  vi_a,
  output logic [7:0]   vi_n,
  input  logic         vi_wait,
  input  logic         vi_rv,
  input  logic [127:0] vi_d,
  // line buffers
  output logic         lb_we,
  output logic [7:0]   lb_wa,
  output logic [127:0] lb_wd
);
  typedef enum logic [2:0] {S_IDLE, S_ADV, S_A0, S_A1, S_A2, S_B0, S_B1, S_WAIT} st_t;
  st_t st;

  // crossings
  logic       r1, r2, r3, u1, u2, u3, pend, pf, pb, pk;
  logic [9:0] pl;
  logic [10:0] l1, l2, l3;
  logic [1:0]  md, fd;
  assign field = fd[1];
  assign urun = u2 ^ u3;
  always_ff @(posedge clk) begin
    l1 <= line_h;
    l2 <= l1;
    l3 <= l2;
    md <= {md[0], mode};
    fd <= {fd[0], field_h};
    if (l2 == l3) line <= md[1] ? {1'b0, l3[10:1]} : l3;
    if (r2 ^ r3) begin
      pl <= req_line;
      pb <= req_band;
      pk <= req_buf;
      if (!req_band) pf <= req_first || pf && pend && st != S_IDLE;
    end
    if (rst) begin
      {r1, r2, r3, u1, u2, u3} <= '0;
      pend <= 1'b0;
    end else begin
      {r1, r2, r3} <= {req_t, r1, r2};
      {u1, u2, u3} <= {urun_t, u1, u2};
      if (r2 ^ r3) pend <= 1'b1;
      else if (st == S_IDLE) pend <= 1'b0;
    end
  end

  // the line: its config, guest address, phys address, beats
  logic [31:0] xf, gt, off, pa, t, wa;
  logic [15:0] sf;
  logic [9:0]  wf, cl, tl;
  logic        fwd, bf, tb, lf;
  logic [5:0]  nl;
  logic [6:0]  nb1, left, j;
  logic [8:0]  r4k;
  logic [5:0]  n;
  (* dont_merge *) logic [127:0] vdq;  // (cp_mm , tex_l1 and the te have the same one)
  always_comb begin
    r4k = 9'd256 - 9'(wa[11:4]);
    n = 6'd32;
    if (7'(n) > left) n = 6'(left);
    if (9'(n) > r4k) n = 6'(r4k);
  end
  always_ff @(posedge clk) begin
    case (st)
      S_IDLE:
        if (pend) begin
          bf <= pk;
          tl <= pl;
          tb <= pb;
          if (pf && !pb) begin
            off <= '0;
            cl <= '0;
            xf <= {fd[1] ? xfl : xfb[31:5], 5'b0};
            scan <= xfb[1:0];
            sf <= {stride[15:5], 5'b0};
            wf <= w;
            gt <= guest_top;
            fwd <= guest_fwd;
          end
        end
      S_ADV:
        if (!tb && cl != tl) begin
          off <= off + 32'(sf);
          cl <= cl + 1'b1;
        end
      S_A0: begin
        pa <= tb ? {12'd0, tl, 10'd0} + {14'd0, tl, 8'd0} : xf + off;
        nl <= tb ? 6'd40 : 6'((wf + 10'd15) >> 4);
        lf <= tb || fwd;
      end
      S_A1: begin
        t <= tb ? {band[31:5], 5'b0} + pa : fwd ? gt + pa : gt - pa;
        nb1 <= {nl, 1'b0} - 1'b1;
        left <= {nl, 1'b0};
      end
      S_A2: wa <= lf ? t : t - {21'b0, nl, 5'b0};
      S_B0: begin
        vi_a <= {wa[31:4], 4'b0};
        vi_n <= 8'(n);
      end
      S_B1:
        if (!vi_wait) begin
          wa <= wa + {20'b0, vi_n, 4'b0};
          left <= left - 7'(vi_n);
        end
      default: ;
    endcase
    lb_wa <= {bf, lf ? j : nb1 - j};
    vdq <= vi_d;
  end
  // the bytes turned round behind the register (the way from mem's is a long one , a load a bit and no logic on it) ; lf
  // stands till the next line's S_A0 , 2 clocks after the last beat's write
  always_comb for (int i = 0; i < 16; i++) lb_wd[8 * i +: 8] = lf ? vdq[8 * i +: 8] : vdq[8 * (15 - i) +: 8];

  always_ff @(posedge clk) begin
    if (rst) begin
      st <= S_IDLE;
      vi_rd <= 1'b0;
      done_t <= 1'b0;
      lb_we <= 1'b0;
    end else begin
      lb_we <= vi_rv;
      case (st)
        S_IDLE: if (pend) st <= S_ADV;
        S_ADV: if (tb || cl == tl) st <= S_A0;
        S_A0: st <= S_A1;
        S_A1: st <= S_A2;
        S_A2:
          if (nl == 6'd0) begin
            done_t <= !done_t;
            done_line <= tl;
            done_band <= tb;
            st <= S_IDLE;
          end else st <= S_B0;
        S_B0: begin
          vi_rd <= 1'b1;
          st <= S_B1;
        end
        S_B1:
          if (!vi_wait) begin
            vi_rd <= 1'b0;
            st <= left == 7'(vi_n) ? S_WAIT : S_B0;
          end
        default:
          if (vi_rv && j == nb1) begin
            done_t <= !done_t;
            done_line <= tl;
            done_band <= tb;
            st <= S_IDLE;
          end
      endcase
    end
    if (st == S_A0) j <= '0;
    else if (vi_rv) j <= j + 1'b1;
  end
endmodule
