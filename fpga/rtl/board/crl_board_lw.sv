// crl_board_lw: the HPS lightweight bridge's register window (0xFF200000, docs/fpga/RTL.md 4.15, 6.14): the AXI-3 slave
// side of the bridge atom (crl_de10 holds the atom), one transaction at a time, AW and W in either order, writes first,
// every response OKAY. Bursts (awlen / arlen, e.g. a 64-bit strd / ldrd or a NEON copy: 32-bit beats, the address up 4
// a beat whatever awburst / awsize, wlast unused) are taken beat by beat as single accesses: a write's beats each
// issued, one B after the last; a read's beats each read, rlast on the last. Byte offsets 0x000-0x0FC go to crl_core's
// register port (rg_*: held until !rg_wait, a read's data rg_rdv any number of clocks later); 0x100-0x13C are the
// board's own registers; everything else is taken and reads 0. Writes w/ wstrb != 0xF are taken and ignored (32-bit
// accesses only). 0x100 VI_CTRL    RW  bit 0 scan out on, bit 1 line double, bit 2 the stats band 0x104 VI_XFB     RW
// the XFB's guest address (bits 5-31), bit 0 alternating fields, bit 1 this one the lower field; a write w/ bit 2: the lower
// field's address in 15 kHz instead, nothing else (reads give the other) 0x108 VI_SIZE    RW  width bits 0-9, lines bits 16-25, bits 10-15 how many pixels right of the middle (-32 .. 31) 0x10C VI_STRIDE  RW  bytes
// a line (bits 5-15) 0x110 AUDIO_DATA RW  a write pushes a sample (waits while the FIFO is full), a read gives the fill
// level 0x114 VI_STATUS  RO  bits 0-10 the raster's line, bit 12 the field from the last picture's end on (15 kHz: 1 the lower), bit 16 underrun (sticky, cleared by this read) 0x118 CLK
// RW  bit 0 the core clock asked (0 base, 1 overclock); reads bit 1 switching (crl_de10's sequencer busy, the asked
// and running clocks differ, or crl_core's reset held), bit 4 the clock running 0x11C BOARD_REV  RO  3 0x120 CLK_KHZ0
// RO  the base clock in kHz (KHZ0) 0x124 CLK_KHZ1   RO  the overclock in kHz (KHZ1) 0x128 VI_BAND    RW  the stats
// band's phys address (bits 5-31; 640 x 30 YUYV, 1280 bytes a line) 0x12C CAPS RO  bit 0 the audio DSP is there, bit 1 VI_XFB's bits 0-1, bit 2 HDMI_MODE, bit 3 its 576p and
// totals, bit 4 AUD_CNT and AUD_VS, bit 5 15 kHz and what goes w/ it: VI_XFB bit 2, VI_SIZE bits 10-15, HDMI_MODE bits 3, 7, 11, 15 (0 up to BOARD_REV 2) 0x130 DSP_KHZ RO  its clock. 0x134 HDMI_MODE RW bits 0 and 2 the output asked (0 1080p, 1 480p, 5 576p; bit 2
// alone is 1080p); reads bit 1 switching (crl_de10's sequencer busy, or the asked and running ones differ), bits 4 and 6 the one
// running; bits 8-10 the pixels a line and 12-14 the lines a frame more than the standard's (-4 .. 3, two's complement;
// 480p and 576p, from the next frame on: crl_board_vi). Bit 3 w/ bit 0: 15 kHz (9 480i / 240p, 13 576i / 288p; bit 7 it runs; bits 12-14
// are half lines a field there), bit 11 composite sync. Bit 15 no signal: the ADV7513 powered down (vid_en), so from
// the reset on, till a write w/o it, or VI_CTRL's first bits (a program that knows no HDMI_MODE or finds 1080p there). vid_en is off too while the mode
// asked is not the one running, so whatever is on the wire is the mode asked. 0x138 AUD_CNT RO  the 48 kHz frames sent since rst (32 bits, wraps):
// clk_aud's lrclk through a 2-flop synchronizer, its falling edges counted here: whatever AUDIO_DATA's queue has, the output's mode or
// the core clock does (a switch stops clk for 0.5 us, a frame's half is 10) 0x13C AUD_VS RO  AUD_CNT at the last vertical
// sync's start (none comes while the output's mode switches). 0x140-0x1FF
// the audio DSP's (docs/fpga/DSP.md 9; DSP_KHZ 0: nothing there, as outside): dsp_* goes to crl_dsp_top's h_* and an access waits
// for its answer, but 0x150 DSP_STAT (RO), its levels, answered here. 0x140 + 4 k its register k, 0x180 + 4 k its counter k. The board's registers live on clk but are reset
// by rst only (not by a clock switch's crl_core reset). clk_busy / clk_cur come from crl_de10's 50 MHz sequencer
// (2-flop synchronizers here).
// After polly2-rtl polly2-de10nano/rtl/hps_lw_bridge.sv (the AXI-3 FSM) and pvr_mmio.sv (the decode, AUDIO_DATA's
// wait).
module crl_board_lw #(
  parameter logic [31:0] KHZ0 = 32'd75000,
  parameter logic [31:0] KHZ1 = 32'd105000,
  parameter logic [31:0] DSP_KHZ = 32'd0
) (
  input  logic        clk,
  input  logic        rst,
  // AXI-3 slave (the bridge atom is the master)
  input  logic [11:0] awid,
  input  logic [20:0] awaddr,
  input  logic [3:0]  awlen,
  input  logic        awvalid,
  output logic        awready,
  input  logic [31:0] wdata,
  input  logic [3:0]  wstrb,
  input  logic        wvalid,
  output logic        wready,
  output logic [11:0] bid,
  output logic        bvalid,
  input  logic        bready,
  input  logic [11:0] arid,
  input  logic [20:0] araddr,
  input  logic [3:0]  arlen,
  input  logic        arvalid,
  output logic        arready,
  output logic [11:0] rid,
  output logic [31:0] rdata,
  output logic        rlast,
  output logic        rvalid,
  input  logic        rready,
  // crl_core's register port
  output logic [7:0]  rg_a,
  output logic        rg_rd,
  output logic        rg_wr,
  output logic [31:0] rg_wd,
  input  logic        rg_wait,
  input  logic        rg_rdv,
  input  logic [31:0] rg_rd_d,
  // the board's registers
  output logic [2:0]  vi_ctrl,
  output logic [31:0] vi_band,
  // the core clock (crl_de10's sequencer: clk_busy, clk_cur asynchronous) and crl_core's reset
  output logic        clk_sel,
  input  logic        clk_busy,
  input  logic        clk_cur,
  input  logic        rst_core,
  // the HDMI output's mode (its own sequencer: vid_busy, vid_cur asynchronous)
  output logic [2:0]  vid_sel,
  input  logic        vid_busy,
  input  logic [2:0]  vid_cur,
  output logic        vid_en,
  output logic        vid_on,   // bit 15 as it is: a signal wanted, in whatever mode
  output logic [5:0]  vid_trim,
  output logic        vid_csync,
  // the sound's frames (clk_aud's lrclk) and the raster's vsync (clk_hdmi), both asynchronous
  input  logic        aud_lr,
  input  logic        vsync,
  output logic [31:0] vi_xfb,
  output logic [31:5] vi_xfl,
  output logic [9:0]  vi_w,
  output logic [9:0]  vi_h,
  output logic [5:0]  vi_dx,
  output logic [15:0] vi_stride,
  input  logic [10:0] vi_line,
  input  logic        vi_field,
  input  logic        vi_urun,
  output logic        aud_wr,
  output logic [31:0] aud_wd,
  input  logic        aud_full,
  input  logic [11:0] aud_level,
  // the audio DSP (crl_dsp_cdc's CPU side)
  output logic        dsp_v,
  output logic        dsp_we,
  output logic [3:0]  dsp_a,
  output logic [31:0] dsp_d,
  input  logic        dsp_ack,
  input  logic [31:0] dsp_q,
  input  logic [7:0]  dsp_st
);
  typedef enum logic [2:0] {S_IDLE, S_WADDR, S_WDATA, S_WISS, S_BRESP, S_RISS, S_RWAIT, S_RRESP} st_t;
  st_t st;

  logic [20:0] a;
  logic [31:0] d;
  logic        f, core, brd, us, wgo, dsp, dst;
  logic [3:0]  bn;
  logic [31:0] br;
  logic [1:0]  cb, cc, mb;
  logic [2:0]  mc, mc1;
  logic        von, vsw;
  logic [2:0]  al, av;
  logic [31:0] acnt, avs;
  always_ff @(posedge clk) begin
    cb <= {cb[0], clk_busy};
    cc <= {cc[0], clk_cur};
    mb <= {mb[0], vid_busy};
    mc1 <= vid_cur;
    mc <= mc1;
    vid_en <= von && !vsw && !rst;
    al <= {al[1:0], aud_lr};
    av <= {av[1:0], vsync};
    if (rst) acnt <= '0;
    else if (al[2:1] == 2'b10) acnt <= acnt + 1'b1;
    if (rst) avs <= '0;
    else if (av[2:1] == 2'b01) avs <= acnt;
  end
  assign vid_on = von;
  assign vsw = mb[1] || mc != vid_sel;
  assign rlast = bn == 4'd0;
  // a write beat issued (S_WISS)
  always_comb
    if (core && f) wgo = rg_wr && !rg_wait;
    else if (dsp && f) wgo = dsp_ack;
    else if (brd && f && a[5:2] == 4'd4) wgo = !aud_full && !aud_wr;
    else wgo = 1'b1;
  assign core  = a[20:8] == 13'd0;
  assign brd   = a[20:8] == 13'd1 && a[7:6] == 2'd0;
  // the DSP's: all but DSP_STAT cross to its clock
  assign dst    = DSP_KHZ != '0 && a[20:8] == 13'd1 && a[7:2] == 6'h14;
  assign dsp    = DSP_KHZ != '0 && a[20:8] == 13'd1 && a[7:6] != 2'd0 && !dst;
  assign dsp_v  = dsp && ((st == S_WISS && f) || st == S_RISS);
  assign dsp_we = st == S_WISS;
  assign dsp_a  = a[7] ? 4'd7 : a[5:2];
  assign dsp_d  = dsp_we ? d : {27'b0, a[6:2]};
  assign rg_a  = {2'b0, a[7:2]};
  assign rg_wd = d;
  always_comb
    case (a[5:2])
      4'd0: br = {29'b0, vi_ctrl};
      4'd1: br = vi_xfb;
      4'd2: br = {6'b0, vi_h, vi_dx, vi_w};
      4'd3: br = {16'b0, vi_stride};
      4'd4: br = {20'b0, aud_level};
      4'd5: br = {15'b0, us, 3'b0, vi_field, 1'b0, vi_line};
      4'd6: br = {27'b0, cc[1], 2'b0, cb[1] || cc[1] != clk_sel || rst_core, clk_sel};
      4'd7: br = 32'd3;
      4'd8: br = KHZ0;
      4'd9: br = KHZ1;
      4'd10: br = vi_band;
      4'd11: br = {26'b0, 5'b11111, DSP_KHZ != '0};
      4'd12: br = DSP_KHZ;
      4'd13: br = {16'b0, !von, vid_trim[5:3], vid_csync, vid_trim[2:0], mc[2:1], 1'b0, mc[0], vid_sel[2:1], vsw, vid_sel[0]};
      4'd14: br = acnt;
      default: br = avs;
    endcase

  always_ff @(posedge clk) begin
    case (st)
      S_IDLE:
        if (awvalid) begin
          bid <= awid;
          a <= awaddr;
          bn <= awlen;
        end else if (wvalid) begin
          d <= wdata;
          f <= &wstrb;
        end else if (arvalid) begin
          rid <= arid;
          a <= araddr;
          bn <= arlen;
        end
      S_WADDR:
        if (awvalid) begin
          bid <= awid;
          a <= awaddr;
          bn <= awlen;
        end
      S_WDATA:
        if (wvalid) begin
          d <= wdata;
          f <= &wstrb;
        end
      S_WISS: begin
        if (brd && f && !(a[5:2] == 4'd4 && (aud_full || aud_wr)))
          case (a[5:2])
            4'd0: begin
              vi_ctrl <= d[2:0];
              if (d[2:0] != '0) von <= 1'b1;
            end
            4'd1:
              if (d[2]) vi_xfl <= d[31:5];
              else vi_xfb <= {d[31:5], 3'b0, d[1:0]};
            4'd2: {vi_h, vi_dx, vi_w} <= d[25:0];
            4'd3: vi_stride <= {d[15:5], 5'b0};
            4'd4: aud_wd <= d;
            4'd6: clk_sel <= d[0];
            4'd10: vi_band <= {d[31:5], 5'b0};
            4'd13: begin
              vid_sel <= {d[3:2] & {2{d[0]}}, d[0]};
              {vid_trim, vid_csync} <= {d[14:12], d[10:8], d[11]};
              von <= !d[15];
            end
            default: ;
          endcase
        if (wgo && bn != 4'd0) begin
          a[20:2] <= a[20:2] + 1'b1;
          bn <= bn - 1'b1;
        end
      end
      S_RISS:
        if (!core) rdata <= brd ? br : dsp ? dsp_q : dst ? {24'b0, dsp_st} : 32'd0;
      S_RWAIT:
        if (rg_rdv) rdata <= rg_rd_d;
      S_RRESP:
        if (rready && bn != 4'd0) begin
          a[20:2] <= a[20:2] + 1'b1;
          bn <= bn - 1'b1;
        end
      default: ;
    endcase
    if (rst) begin
      st <= S_IDLE;
      {awready, wready, arready, bvalid, rvalid, rg_rd, rg_wr, aud_wr, us} <= '0;
      {vi_ctrl, vi_xfb, vi_h, vi_w, vi_stride, vi_band, clk_sel, vid_sel, vid_trim, vid_csync, vi_xfl, vi_dx, von} <= '0;
    end else begin
      {awready, wready, arready, aud_wr} <= '0;
      if (vi_urun) us <= 1'b1;
      case (st)
        S_IDLE:
          if (awvalid) begin
            awready <= 1'b1;
            st <= S_WDATA;
          end else if (wvalid) begin
            wready <= 1'b1;
            st <= S_WADDR;
          end else if (arvalid) begin
            arready <= 1'b1;
            st <= S_RISS;
          end
        S_WADDR:
          if (awvalid) begin
            awready <= 1'b1;
            st <= S_WISS;
          end
        S_WDATA:
          if (wvalid) begin
            wready <= 1'b1;
            st <= S_WISS;
          end
        S_WISS: begin
          if (core && f) rg_wr <= !rg_wr || rg_wait;
          if (brd && f && a[5:2] == 4'd4 && wgo) aud_wr <= 1'b1;
          if (wgo) begin
            if (bn != 4'd0) st <= S_WDATA;
            else begin
              bvalid <= 1'b1;
              st <= S_BRESP;
            end
          end
        end
        S_BRESP:
          if (bready) begin
            bvalid <= 1'b0;
            st <= S_IDLE;
          end
        S_RISS:
          if (core) begin
            if (!rg_rd) rg_rd <= 1'b1;
            else if (!rg_wait) begin
              rg_rd <= 1'b0;
              st <= S_RWAIT;
            end
          end else if (!dsp || dsp_ack) begin
            if (brd && a[5:2] == 4'd5) us <= vi_urun;
            rvalid <= 1'b1;
            st <= S_RRESP;
          end
        S_RWAIT:
          if (rg_rdv) begin
            rvalid <= 1'b1;
            st <= S_RRESP;
          end
        default:
          if (rready) begin
            rvalid <= 1'b0;
            st <= bn != 4'd0 ? S_RISS : S_IDLE;
          end
      endcase
    end
  end
endmodule
