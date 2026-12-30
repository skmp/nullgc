// crl_board_vi: the VI's scan out side (docs/fpga/RTL.md 6.14), all on clk_hdmi: a 1080p raster (CEA-861: 2200 x
// 1125, syncs positive; 148.5 MHz is 60 Hz) or a 480p / 576p one (mode, below), the XFB 2x nearest (4x vertically w/ line
// double) in a window centred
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
// 480p and 576p (mode, from crl_de10's clock switch: it moves only w/ this module in reset and its clock gated): CEA-861's
// 720 x 480 (858 x 525; 27 MHz is 59.94 Hz) and 720 x 576 (864 x 625; 50 Hz), syncs negative, the XFB 1:1 (each line twice
// w/ line double), x 360 - w / 2 .. 360 + w / 2, the lines past 480 / 576 output lines cropped. It is the same machine at half the scale: vc counts half lines (two
// a line: 1050 a frame, 960 shown; 576p 1250, 1152), and the window's x is taken from 2 hc, so everything between the counters and the
// line buffers is in 1080p's units: a source line is 2 (4 w/ line double) units high, and the lookahead of 2 units is one
// output line, 31.8 us (1080p's two are 29.6): what is shown and what is fetched are always different buffers, a line's
// source is the line before's plus one at most. The band is 640 x 30 there, x 40-679 on output lines 0-29. Alternating
// fields want line double (1 line lit, 1 black); a source line of one output line has no place for the other field: lit.
// The totals of the two (cfg_trim: pixels a line, bits 0-2, and lines, bits 3-5, more than the standard's, -4 .. 3; for the
// game's own rate) come w/ the rest at the frame's latch and are the raster's from the next line 0 on: a frame has one
// pair from its line 0 to its last. The back porches take the difference: what is shown, the syncs and the front porches
// don't know. The last clock and the last line are found a clock ahead (he, ve): the counters' ends are one register.
// 15 kHz (mode bit 2 w/ bit 0): CEA-861's 720(1440) x 480i / 240p (1716 clocks a line) and x 576i / 288p (1728), each pixel two
// clocks long, a field at a time: 240 (288) lines, the syncs negative. The same units again: vc counts half lines, two a line, a
// source line is one output line, hc is the window's x as it is. cfg_trim's lines are half lines a field there: more than
// 525 (625), -4 .. 3 (-3 at 625: 621 leave no front porch). An odd number is interlaced: the fields take turns, fl the one to come from the first blank line on (0 the
// upper: 262 / 312 lines after the one before's first, its vsync w/ hsync; 1 the lower: 263 / 313, its vsync half a line
// off hsync, so its lines sit between the upper's); an even one is progressive, every field as the upper. The syncs stand
// at the standard's distance before the picture, what the totals change is the front porch. The half lines
// come from one comparator (nx, q): 128 clocks before each half line's start, and it. Composite sync (cfg_csync) on hs: vsync's lines
// low but for those 128 clocks (4.7 us) before each half line (the serration), hsync's pulses else; no equalizing pulses. vs is
// the same w/ it.
// cfg_dx moves the picture right by that many of its pixels (two's complement): the driver keeps it on the screen.
// vsync is the vertical sync active high in every mode (the interrupt).
// After polly2-rtl polly2-de10nano/rtl/spg.sv (the raster, the two-line lookahead, the request toggle, the underrun).
module crl_board_vi (
  input  logic         clk,      // clk_hdmi
  input  logic         rst,
  input  logic [2:0]   mode,     // 0 1080p, 1 480p, 3 576p, 5 480i / 240p, 7 576i / 288p: static but in reset
  // config (clk's registers, quasi-static)
  input  logic         cfg_on,
  input  logic         cfg_dbl,
  input  logic [9:0]   cfg_w,
  input  logic [9:0]   cfg_h,
  input  logic         cfg_band,
  input  logic [5:0]   cfg_trim,
  input  logic [5:0]   cfg_dx,
  input  logic         cfg_csync,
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
  output logic         fl,       // the field to come (15 kHz: 1 the lower)
  // line buffers
  output logic [7:0]   lb_ra,
  input  logic [127:0] lb_rd,
  // video
  output logic [23:0]  hd,
  output logic         hs,
  output logic         vs,
  output logic         de,
  output logic         vsync
);
  localparam int HA = 1920, HFP = 88, HSY = 44, HBP = 148, VA = 1080, VFP = 4, VSY = 5, VBP = 36;
  // 480p, the vertical ones in half lines
  localparam int HA4 = 720, HFP4 = 16, HSY4 = 62, HBP4 = 60, VA4 = 960, VFP4 = 18, VSY4 = 12, VBP4 = 60;
  // 576p, as well
  localparam int HFP5 = 12, HSY5 = 64, HBP5 = 68, VA5 = 1152, VFP5 = 10, VSY5 = 10, VBP5 = 78;
  localparam int HT4 = HA4 + HFP4 + HSY4 + HBP4, HT5 = HA4 + HFP5 + HSY5 + HBP5;
  localparam int VT4 = VA4 + VFP4 + VSY4 + VBP4, VT5 = VA5 + VFP5 + VSY5 + VBP5;
  // 15 kHz, in clocks (the back porch is the rest), and in half lines, the picture and from vsync's start to the picture's
  localparam int HAK = 1440, HFPK = 38, HSYK = 124, HTK = 1716, VAK = 480, VBK = 36, VSYK = 6;
  localparam int HFPK5 = 24, HSYK5 = 126, HTK5 = 1728, VAK5 = 576, VBK5 = 44;
  localparam int BW = 640, BH = 30;

  logic [11:0] hc;
  logic [10:0] vc;
  assign line = vc;

  // the mode and its numbers (registers that stand still while the raster runs): the clock before a line's last (the
  // totals': from the frame's line 0 on), the last line, the active ones, the syncs' edges
  logic        m, m5, k, x2, il, he, ve;
  logic [2:0]  th, tv;
  logic [11:0] hl, hln, ha, hs0, hs1;
  logic [10:0] vl, vln, va, vs0, vs1;
  always_ff @(posedge clk) begin
    m <= mode[0];
    m5 <= &mode[1:0];
    k <= mode[2];
    x2 <= m && !k;
    il <= k && !tv[0];
    hln <= k ? 12'(m5 ? HTK5 - 2 : HTK - 2) + {{8{th[2]}}, th, 1'b0} : m ? 12'(m5 ? HT5 - 2 : HT4 - 2) + {{9{th[2]}}, th} : 12'(HA + HFP + HSY + HBP - 2);
    // (an interlaced period: from the upper field's first line to the lower's a half line more than from there on)
    vln <= k ? 11'(m5 ? 625 - 2 : 525 - 2) + {{8{tv[2]}}, tv} + {{10{il && fl}}, il} : m ? 11'(m5 ? VT5 - 2 : VT4 - 2) + {{7{tv[2]}}, tv, 1'b0} : 11'(VA + VFP + VSY + VBP - 1);
    if (vc == 11'd0) begin
      hl <= hln;
      vl <= vln;
    end
    ha <= k ? 12'(HAK) : m ? 12'(HA4) : 12'(HA);
    hs0 <= k ? 12'(m5 ? HAK + HFPK5 : HAK + HFPK) : m ? 12'(m5 ? HA4 + HFP5 : HA4 + HFP4) : 12'(HA + HFP);
    hs1 <= k ? 12'(m5 ? HAK + HFPK5 + HSYK5 : HAK + HFPK + HSYK) : m ? 12'(m5 ? HA4 + HFP5 + HSY5 : HA4 + HFP4 + HSY4) : 12'(HA + HFP + HSY);
    va <= k ? 11'(m5 ? VAK5 : VAK) : m ? 11'(m5 ? VA5 : VA4) : 11'(VA);
    vs0 <= k ? vl - 11'(m5 ? VBK5 : VBK) : m ? 11'(m5 ? VA5 + VFP5 : VA4 + VFP4) : 11'(VA + VFP);
    vs1 <= k ? vs0 + 11'(VSYK) : m ? 11'(m5 ? VA5 + VFP5 + VSY5 : VA4 + VFP4 + VSY4) : 11'(VA + VFP + VSY);
  end
  always_ff @(posedge clk) begin
    ve <= vc == vl;
    if (rst) begin
      hc <= '0;
      vc <= '0;
      he <= 1'b0;
    end else begin
      he <= hc == hl;
      hc <= he ? 12'd0 : hc + 1'b1;
      if (he) vc <= ve ? 11'd0 : vc + {9'd0, m, !m};
    end
  end

  // the frame's latch: the first blank line's first clock
  logic lat;
  assign lat = vc == va && hc == 12'd0;

  // config: synchronizer, stability filter, the frame latch and what follows from it (settled in 6 clocks)
  logic [35:0] c1, c2, c3, cs;
  logic        on_f, dbl_f, band_f, kb, cy;
  logic [5:0]  dx;
  logic [9:0]  w_f, h_f;
  logic [11:0] oh, ohc, y0, y1, x0, w2, l60;
  always_ff @(posedge clk) begin
    c1 <= {cfg_csync, cfg_dx, cfg_trim, cfg_band, cfg_on, cfg_dbl, cfg_w, cfg_h};
    c2 <= c1;
    c3 <= c2;
    if (c2 == c3) cs <= c3;
    if (lat) begin
      dbl_f <= cs[20];
      w_f <= cs[19:10] > 10'd640 ? 10'd640 : {cs[19:11], 1'b0};
      h_f <= cs[9:0];
      {cy, dx} <= cs[35:29];
    end
    if (rst) fl <= 1'b0;
    else if (lat) fl <= k && !cs[26] && !fl;
    if (lat || rst) {tv, th} <= cs[28:23];
    if (rst) {band_f, on_f} <= '0;
    else if (lat) {band_f, on_f} <= cs[22:21];
    oh <= dbl_f ? {h_f, 2'b0} : {1'b0, h_f, 1'b0};
    ohc <= oh > 12'(va) ? 12'(va) : oh;
    y0 <= {1'b0, 10'((12'(va) - ohc) >> 2), !m && ohc[1]};
    y1 <= y0 + ohc;
    l60 <= 12'd60 - y0;
    kb <= y0 <= 12'd60 && (dbl_f ? l60[2] : l60[1]);
    x0 <= (m ? 12'(HA4) : 12'(HA / 2)) - 12'(w_f) + {{5{dx[5]}}, dx, 1'b0};
    w2 <= {1'b0, w_f, 1'b0};
  end

  // line constants (vc moves at hc 0; settled from hc 3): the lookahead line (vc + 2) and the displayed one; the band's
  // lines (bl, bv*) take the place of the XFB's
  logic [11:0] yl, lrel, vrel, xs, ws;
  logic        lin, lin3, vin, vin2, vlit, dfirst, bl, bl3, bv1, bv2, db, lb, all;
  logic [9:0]  lsrc, dsrc;
  logic [1:0]  sc1, sc2;
  always_ff @(posedge clk) begin
    sc1 <= scan;
    sc2 <= sc1;
    // (the last two lines, 480p's last one: past the frame's end)
    yl <= vc == vl || !m && vc == 11'(VA + VFP + VSY + VBP - 2) ? {11'd0, !m && vc == vl} : 12'(vc) + 12'd2;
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
    all <= !sc2[0] || m && !dbl_f;
    vlit <= vin && (bv1 || all || (dbl_f ? vrel[1] : vrel[0]) == sc2[1]);
    bv2 <= bv1;
    xs <= bv1 ? (m ? 12'(HA4 - BW) : 12'(HA / 2 - BW)) : x0;
    ws <= bv1 ? 12'(2 * BW) : w2;
    lsrc <= bl ? 10'(yl[11:1]) : dbl_f ? lrel[11:2] : lrel[10:1];
    lb <= bl ? yl[1] ^ kb : dbl_f ? lrel[2] : lrel[1];
    lin3 <= lin;
    bl3 <= bl;
  end

  // requests at hc 4 (hc 1920 into the shown band's buffer), once a source line; a buffer's line (bl0 / bl1, valid bv)
  // set by the fetch's done (done_line stable from its toggle); the underrun check at hc 8 of a source line's first
  // output line
  logic [10:0] bl0, bl1, dl;
  logic [9:0]  last, blast;
  logic [1:0]  bv;
  logic        have, bhave, d1, d2, d3, ok, rq, brq, cf, dk;
  assign ok = db ? bv[1] && bl1 == {bv2, dsrc} : bv[0] && bl0 == {bv2, dsrc};
  always_ff @(posedge clk) cf <= bv2 && db == lb;   // (lb stands from hc 3: there for hc 4)
  // the line done through a register of its own (dl) , nothing in front of it : the crossing's 6 ns are the wire's . w/ d2 ^ d3 it holds
  // what was there a clock after d1 took the toggle : the line stands by then
  assign dk = dl[0] ^ (dl[10] && kb);
  assign rq = hc == (cf ? 12'(HA) : 12'd4) && lin3 && (!have || lsrc != last);
  assign brq = hc == 12'd4 && bl3 && (!bhave || lsrc != blast);
  assign w_frm = w_f;
  always_ff @(posedge clk) begin
    dl <= {done_band, done_line};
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
      if (dk) bl1 <= dl;
      else bl0 <= dl;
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
      if (lat) begin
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

  // the read: s1 the window x (480p: twice the pixel's), s2 the beat address, s3 the buffer word, s4 y u v, s5-s9 the
  // conversion; de and the syncs' terms a clock ahead of their pipe
  logic [11:0] xr;
  logic        m2, m3, m4;
  logic [2:0]  sl2, sl3;
  logic [31:0] w32;
  logic [7:0]  y4, u4, v4, rr, gg, bb;
  logic [6:0][2:0] sp;
  logic        dh, dv, hg, hn, ve0, vm, ve1, tk, vk, ck;
  logic [1:0]  q;
  logic [11:0] nx, hh;
  assign w32 = lb_rd[32 * sl3[2:1] +: 32];
  always_ff @(posedge clk) begin
    xr <= (x2 ? {hc[10:0], 1'b0} : hc) - xs;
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
      {dh, dv, hg, hn, ve0, vm, ve1} <= '0;
    end else begin
      m2 <= vlit && xr < ws;
      m3 <= m2;
      m4 <= m3;
      dh <= hc < ha;
      dv <= vc < va;
      hg <= hc >= hs0;
      hn <= hc < hs1;
      ve0 <= vc == vs0;
      vm <= vc > vs0 && vc < vs1;
      ve1 <= vc == vs1;
      sp <= {sp[5:0], dh && dv, ck ? !q[0] : hg && hn, k ? vk : ve0 && hg || vm || ve1 && !hg};
    end
  end
  // 15 kHz's vsync (vk; ck: w/ composite sync): q counts a line's four points, the half line's (1) and the line's (3) starts and the
  // 128 clocks before each (0, 2); nx the next one's hc, two clocks early (hh: the half
  // line's, a register that stands still: the sums are not in one clock)
  always_ff @(posedge clk) begin
    hh <= 12'(m5 ? HAK + HFPK5 - 2 : HAK + HFPK - 2) - 12'(hl[11:1]);
    nx <= (q[1] ? 12'(m5 ? HAK + HFPK5 - 1 : HAK + HFPK - 1) : hh) - (q[0] ? 12'd0 : 12'd128);
    if (rst || !k) {tk, q, vk, ck} <= '0;
    else begin
      tk <= hc == nx;
      if (tk) q <= q + 1'b1;
      if (tk && q[0] && q[1] != fl && (ve0 || ve1)) {vk, ck} <= {ve0, ve0 && cy};
    end
  end
  crl_board_yuv u_yuv (.clk(clk), .rst(rst), .m(m4), .y(y4), .u(u4), .v(v4), .r(rr), .g(gg), .b(bb));
  assign hd = {rr, gg, bb};
  always_ff @(posedge clk) begin
    {de, hs, vs} <= sp[6] ^ {1'b0, m, m};
    vsync <= sp[6][0];
  end
endmodule
