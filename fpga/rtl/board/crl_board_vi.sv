// crl_board_vi: the VI's scan out side (docs/fpga/RTL.md 6.14), all on clk_hdmi: a 1080p raster (CEA-861: 2200 x
// 1125, syncs positive; 148.5 MHz is 60 Hz), the XFB 2x nearest (4x vertically w/ line double) in a window centred
// on the screen (x 960 - w .. 960 + w; the lines past 1080 output lines cropped), black elsewhere. A source line is
// requested two output lines ahead of its first output line (a toggle w/ its payload, the source line and whether
// it is the frame's first request, to the fetch, crl_board_vif) and read from the line buffers as YUYV, a 16-byte
// beat every 16 output pixels, through crl_board_yuv. The fetch toggles done_t a line w/ the line it fetched
// (done_line); each buffer keeps the last line done into it (cleared at line 1080), and a line that is not its
// buffer's by its first output line is an underrun (urun_t toggles): a request the fetch dropped costs its line
// only. The config (on, dbl, w, h) comes from clk's registers through a 2-flop synchronizer w/ a stability filter
// (adopted when two samples agree) and is latched once a frame at line 1080 (before the next frame's first request,
// at line 1123 when the window starts at line 0); the fetch takes the frame's width from here (w_frm, quasi-static:
// it moves at line 1080, the fetch samples it w/ the frame's first request). Video outputs are registered and
// aligned, 9 clocks after the counters.
// The stats band (cfg_band, latched w/ the rest): output lines 0-59 show a 640 x 30 YUYV band (VI_BAND, phys, the
// fetch's) 2x each way at x 320-1599, over the XFB where they meet; its lines are requested like the XFB's (req_band,
// the source line 0-29) two output lines ahead, and the buffers' tags carry the band bit (done_band). A line's buffer
// (req_buf) is its parity, the band's flipped (kb) so its last line (shown on lines 58-59) is not the buffer of the
// XFB line shown on line 60 (asked on line 58); an XFB line asked on line 59 into the band's buffer (line 60 the last
// of its source line) waits for hc 1920, the band's reads done, still over a line ahead. After polly2-rtl spg.sv's
// FB_TOP band (640 x 30 shown 2x above the game).
// Alternating fields (scan bit 0: on, bit 1: the XFB is the lower field; crl_board_vif's, sampled w/ the address the frame
// shows, so the two can't split): each line of the field on its own place of the frame, the other field's lines black:
// 2 output lines lit, 2 black w/ line double (the lower field 2 lines lower), 1 and 1 without. Only the pixels are
// gated: the window, the requests, the underrun check and the band are the same.
// After polly2-rtl polly2-de10nano/rtl/spg.sv (the raster, the two-line lookahead, the request toggle, the underrun).
module crl_board_vi (
  input  logic         clk,      // clk_hdmi
  input  logic         rst,
  // config (clk's registers, quasi-static)
  input  logic         cfg_on,
  input  logic         cfg_dbl,
  input  logic [9:0]   cfg_w,
  input  logic [9:0]   cfg_h,
  input  logic         cfg_band,
  // the fetch (crl_board_vif)
  output logic         req_t,
  output logic [9:0]   req_line,
  output logic         req_first,
  output logic         req_band,
  output logic         req_buf,
  input  logic         done_t,
  input  logic [9:0]   done_line,
  input  logic         done_band,
  output logic [9:0]   w_frm,
  input  logic [1:0]   scan,     // clk's, moves w/ the frame's first request only
  output logic         urun_t,
  output logic [10:0]  line,
  // line buffers
  output logic [7:0]   lb_ra,
  input  logic [127:0] lb_rd,
  // video
  output logic [23:0]  hd,
  output logic         hs,
  output logic         vs,
  output logic         de
);
  localparam int HA = 1920, HFP = 88, HSY = 44, HBP = 148, VA = 1080, VFP = 4, VSY = 5, VBP = 36;
  localparam logic [11:0] HT = 12'(HA + HFP + HSY + HBP), HS0 = 12'(HA + HFP), HS1 = 12'(HA + HFP + HSY);
  localparam logic [10:0] VT = 11'(VA + VFP + VSY + VBP), VS0 = 11'(VA + VFP), VS1 = 11'(VA + VFP + VSY);
  localparam int BW = 640, BH = 30;

  logic [11:0] hc;
  logic [10:0] vc;
  assign line = vc;
  always_ff @(posedge clk)
    if (rst) begin
      hc <= '0;
      vc <= '0;
    end else if (hc == HT - 1'b1) begin
      hc <= '0;
      vc <= vc == VT - 1'b1 ? 11'd0 : vc + 1'b1;
    end else hc <= hc + 1'b1;

  // config: synchronizer, stability filter, the frame latch and what follows from it (settled in 6 clocks)
  logic [22:0] c1, c2, c3, cs;
  logic        on_f, dbl_f, band_f, kb;
  logic [9:0]  w_f, h_f;
  logic [11:0] oh, ohc, y0, y1, x0, w2, l60;
  always_ff @(posedge clk) begin
    c1 <= {cfg_band, cfg_on, cfg_dbl, cfg_w, cfg_h};
    c2 <= c1;
    c3 <= c2;
    if (c2 == c3) cs <= c3;
    if (vc == 11'(VA) && hc == 12'd0) begin
      dbl_f <= cs[20];
      w_f <= cs[19:10] > 10'd640 ? 10'd640 : {cs[19:11], 1'b0};
      h_f <= cs[9:0];
    end
    if (rst) {band_f, on_f} <= '0;
    else if (vc == 11'(VA) && hc == 12'd0) {band_f, on_f} <= cs[22:21];
    oh <= dbl_f ? {h_f, 2'b0} : {1'b0, h_f, 1'b0};
    ohc <= oh > 12'(VA) ? 12'(VA) : oh;
    y0 <= (12'(VA) - ohc) >> 1;
    y1 <= y0 + ohc;
    l60 <= 12'd60 - y0;
    kb <= y0 <= 12'd60 && (dbl_f ? l60[2] : l60[1]);
    x0 <= 12'd960 - 12'(w_f);
    w2 <= {1'b0, w_f, 1'b0};
  end

  // line constants (vc moves at hc 0; settled from hc 3): the lookahead line (vc + 2) and the displayed one; the band's
  // lines (bl, bv*) take the place of the XFB's
  logic [11:0] yl, lrel, vrel, xs, ws;
  logic        lin, lin3, vin, vin2, vlit, dfirst, bl, bl3, bv1, bv2, db, lb;
  logic [9:0]  lsrc, dsrc;
  logic [1:0]  sc1, sc2;
  always_ff @(posedge clk) begin
    sc1 <= scan;
    sc2 <= sc1;
    yl <= vc >= VT - 11'd2 ? 12'(vc) + 12'd2 - 12'(VT) : 12'(vc) + 12'd2;
    vrel <= 12'(vc) - y0;
    bv1 <= band_f && vc < 11'(2 * BH);
    vin <= on_f && 12'(vc) >= y0 && 12'(vc) < y1 || band_f && vc < 11'(2 * BH);
    lrel <= yl - y0;
    bl <= band_f && yl < 12'(2 * BH);
    lin <= on_f && yl >= y0 && yl < y1 && !(band_f && yl < 12'(2 * BH));
    dsrc <= bv1 ? 10'(vc[10:1]) : dbl_f ? vrel[11:2] : vrel[10:1];
    db <= bv1 ? vc[1] ^ kb : dbl_f ? vrel[2] : vrel[1];
    dfirst <= bv1 ? !vc[0] : dbl_f ? vrel[1:0] == 2'd0 : !vrel[0];
    vin2 <= vin;
    vlit <= vin && (bv1 || !sc2[0] || (dbl_f ? vrel[1] : vrel[0]) == sc2[1]);
    bv2 <= bv1;
    xs <= bv1 ? 12'(960 - BW) : x0;
    ws <= bv1 ? 12'(2 * BW) : w2;
    lsrc <= bl ? 10'(yl[11:1]) : dbl_f ? lrel[11:2] : lrel[10:1];
    lb <= bl ? yl[1] ^ kb : dbl_f ? lrel[2] : lrel[1];
    lin3 <= lin;
    bl3 <= bl;
  end

  // requests at hc 4 (hc 1920 into the shown band's buffer), once a source line; a buffer's line (bl0 / bl1, valid bv)
  // set by the fetch's done (done_line stable from its toggle); the underrun check at hc 8 of a source line's first
  // output line
  logic [10:0] bl0, bl1;
  logic [9:0]  last, blast;
  logic [1:0]  bv;
  logic        have, bhave, d1, d2, d3, ok, rq, brq, cf, dk;
  assign ok = db ? bv[1] && bl1 == {bv2, dsrc} : bv[0] && bl0 == {bv2, dsrc};
  assign cf = bv2 && db == lb;
  assign dk = done_line[0] ^ (done_band && kb);
  assign rq = hc == (cf ? 12'(HA) : 12'd4) && lin3 && (!have || lsrc != last);
  assign brq = hc == 12'd4 && bl3 && (!bhave || lsrc != blast);
  assign w_frm = w_f;
  always_ff @(posedge clk) begin
    d1 <= done_t;
    d2 <= d1;
    d3 <= d2;
    if (rq || brq) begin
      req_line <= lsrc;
      req_first <= rq && !have;
      req_band <= brq;
      req_buf <= lb;
    end
    if (rq) last <= lsrc;
    if (brq) blast <= lsrc;
    if (d2 ^ d3) begin
      if (dk) bl1 <= {done_band, done_line};
      else bl0 <= {done_band, done_line};
    end
    if (rst) begin
      req_t <= 1'b0;
      have <= 1'b0;
      bhave <= 1'b0;
      bv <= '0;
      urun_t <= 1'b0;
      d1 <= 1'b0;
      d2 <= 1'b0;
      d3 <= 1'b0;
    end else begin
      if (vc == 11'(VA) && hc == 12'd0) begin
        have <= 1'b0;
        bhave <= 1'b0;
        bv <= '0;
      end else begin
        if (rq) have <= 1'b1;
        if (brq) bhave <= 1'b1;
        if (rq || brq) req_t <= !req_t;
        if (d2 ^ d3) bv[dk] <= 1'b1;
      end
      if (hc == 12'd8 && vin2 && dfirst && !ok)
        urun_t <= !urun_t;
    end
  end

  // the read: s1 the window x, s2 the beat address, s3 the buffer word, s4 y u v, s5-s9 the conversion
  logic [11:0] xr;
  logic        m2, m3, m4;
  logic [2:0]  sl2, sl3;
  logic [31:0] w32;
  logic [7:0]  y4, u4, v4, rr, gg, bb;
  logic [7:0][2:0] sp;
  assign w32 = lb_rd[32 * sl3[2:1] +: 32];
  always_ff @(posedge clk) begin
    xr <= hc - xs;
    lb_ra <= {db, xr[10:4]};
    sl2 <= xr[3:1];
    sl3 <= sl2;
    y4 <= sl3[0] ? w32[23:16] : w32[7:0];
    u4 <= w32[15:8];
    v4 <= w32[31:24];
    if (rst) begin
      m2 <= 1'b0;
      m3 <= 1'b0;
      m4 <= 1'b0;
      sp <= '0;
    end else begin
      m2 <= vlit && xr < ws;
      m3 <= m2;
      m4 <= m3;
      sp <= {sp[6:0], hc < 12'(HA) && vc < 11'(VA), hc >= HS0 && hc < HS1,
             vc == VS0 && hc >= HS0 || vc > VS0 && vc < VS1 || vc == VS1 && hc < HS0};
    end
  end
  crl_board_yuv u_yuv (.clk(clk), .rst(rst), .m(m4), .y(y4), .u(u4), .v(v4), .r(rr), .g(gg), .b(bb));
  assign hd = {rr, gg, bb};
  always_ff @(posedge clk) {de, hs, vs} <= sp[7];
endmodule
