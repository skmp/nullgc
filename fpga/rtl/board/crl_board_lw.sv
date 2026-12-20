// crl_board_lw: the HPS lightweight bridge's register window (0xFF200000, docs/fpga/RTL.md 4.15, 6.14): the AXI-3
// slave side of the bridge atom (crl_de10 holds the atom), single beats, one transaction at a time, AW and W in either
// order, writes first, every response OKAY. Byte offsets 0x000-0x0FC go to crl_core's register port (rg_*: held
// until !rg_wait, a read's data rg_rdv any number of clocks later); 0x100-0x11C are the board's own registers;
// everything else is taken and reads 0. Writes w/ wstrb != 0xF are taken and ignored (32-bit accesses only).
//   0x100 VI_CTRL    RW  bit 0 scan out on, bit 1 line double
//   0x104 VI_XFB     RW  the XFB's guest address (bits 5-31)
//   0x108 VI_SIZE    RW  width bits 0-9, lines bits 16-25
//   0x10C VI_STRIDE  RW  bytes a line (bits 5-15)
//   0x110 AUDIO_DATA RW  a write pushes a sample (waits while the FIFO is full), a read gives the fill level
//   0x114 VI_STATUS  RO  bits 0-10 the raster's line, bit 16 underrun (sticky, cleared by this read)
//   0x11C BOARD_REV  RO  1
// After polly2-rtl polly2-de10nano/rtl/hps_lw_bridge.sv (the AXI-3 FSM) and pvr_mmio.sv (the decode, AUDIO_DATA's
// wait).
module crl_board_lw (
  input  logic        clk,
  input  logic        rst,
  // AXI-3 slave (the bridge atom is the master)
  input  logic [11:0] awid,
  input  logic [20:0] awaddr,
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
  input  logic        arvalid,
  output logic        arready,
  output logic [11:0] rid,
  output logic [31:0] rdata,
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
  output logic [1:0]  vi_ctrl,
  output logic [31:0] vi_xfb,
  output logic [9:0]  vi_w,
  output logic [9:0]  vi_h,
  output logic [15:0] vi_stride,
  input  logic [10:0] vi_line,
  input  logic        vi_urun,
  output logic        aud_wr,
  output logic [31:0] aud_wd,
  input  logic        aud_full,
  input  logic [11:0] aud_level
);
  typedef enum logic [2:0] {S_IDLE, S_WADDR, S_WDATA, S_WISS, S_BRESP, S_RISS, S_RWAIT, S_RRESP} st_t;
  st_t st;

  logic [20:0] a;
  logic [31:0] d;
  logic        f, core, brd, us;
  logic [31:0] br;
  assign core  = a[20:8] == 13'd0;
  assign brd   = a[20:8] == 13'd1 && a[7:5] == 3'd0;
  assign rg_a  = {2'b0, a[7:2]};
  assign rg_wd = d;
  always_comb
    case (a[4:2])
      3'd0: br = {30'b0, vi_ctrl};
      3'd1: br = vi_xfb;
      3'd2: br = {6'b0, vi_h, 6'b0, vi_w};
      3'd3: br = {16'b0, vi_stride};
      3'd4: br = {20'b0, aud_level};
      3'd5: br = {15'b0, us, 5'b0, vi_line};
      3'd7: br = 32'd1;
      default: br = '0;
    endcase

  always_ff @(posedge clk) begin
    case (st)
      S_IDLE:
        if (awvalid) begin
          bid <= awid;
          a <= awaddr;
        end else if (wvalid) begin
          d <= wdata;
          f <= &wstrb;
        end else if (arvalid) begin
          rid <= arid;
          a <= araddr;
        end
      S_WADDR:
        if (awvalid) begin
          bid <= awid;
          a <= awaddr;
        end
      S_WDATA:
        if (wvalid) begin
          d <= wdata;
          f <= &wstrb;
        end
      S_WISS:
        if (brd && f && !(a[4:2] == 3'd4 && (aud_full || aud_wr)))
          case (a[4:2])
            3'd0: vi_ctrl <= d[1:0];
            3'd1: vi_xfb <= {d[31:5], 5'b0};
            3'd2: {vi_h, vi_w} <= {d[25:16], d[9:0]};
            3'd3: vi_stride <= {d[15:5], 5'b0};
            3'd4: aud_wd <= d;
            default: ;
          endcase
      S_RISS:
        if (!core) rdata <= brd ? br : 32'd0;
      S_RWAIT:
        if (rg_rdv) rdata <= rg_rd_d;
      default: ;
    endcase
    if (rst) begin
      st <= S_IDLE;
      {awready, wready, arready, bvalid, rvalid, rg_rd, rg_wr, aud_wr, us} <= '0;
      {vi_ctrl, vi_xfb, vi_h, vi_w, vi_stride} <= '0;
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
        S_WISS:
          if (core && f) begin
            if (!rg_wr) rg_wr <= 1'b1;
            else if (!rg_wait) begin
              rg_wr <= 1'b0;
              bvalid <= 1'b1;
              st <= S_BRESP;
            end
          end else if (brd && f && a[4:2] == 3'd4) begin
            if (!aud_full && !aud_wr) begin
              aud_wr <= 1'b1;
              bvalid <= 1'b1;
              st <= S_BRESP;
            end
          end else begin
            bvalid <= 1'b1;
            st <= S_BRESP;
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
          end else begin
            if (brd && a[4:2] == 3'd5) us <= vi_urun;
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
            st <= S_IDLE;
          end
      endcase
    end
  end
endmodule
