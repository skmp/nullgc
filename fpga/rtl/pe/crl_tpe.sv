// crl_tpe: the first DUT of the clipper-rtl-lite bench (docs/fpga/SIM.md): command FIFO, tile buffer (colour and z,
// 1024 x 24 bits each), the tile's clear / fill / store, and the pixel engine (crl_pe) with the depth test. It is the
// back end of the tile engine (COMMANDS.md 6.6, 9): the ISP's depth writes, the TSP's shaded pixels and the tile
// sequencer's loads and stores arrive as ops, in the order the C model touches its tile buffer.
//
// Ops (cmd[95:92]; the payload's fields below; docs/fpga/SIM.md 3):
//   NOP    0
//   BEGIN  1  a new tile: dirty bits cleared; cclr [48] fills colour with cval [23:0], zclr [49] fills z with
//             zval [47:24] (1024 clocks, the pending-clear synthesis of COMMANDS.md 9.2)
//   FILL   2  tile word idx [9:0] from SDRAM: colour [35:12] when wc [10], z [59:36] when wz [11]
//   BP     3  a raw BP word [31:0] of the PE group: 0x40 ZMODE, 0x41 BLEND, 0x42 CONST_ALPHA, 0x43 PE_CTRL,
//             0xF2 FOG_COLOR are kept, others ignored
//   WMASK  4  the state header's WMASK [23:0]
//   ZISP   5  the ISP's depth test at idx [9:0]: z [33:10], func [36:34], update [37], z16 [38]
//   PX     6  a shaded pixel at idx [9:0]: rgba [41:10] (r low), z [65:42], fog factor [74:66], pez [75] (the depth
//             test is the PE's: BP_ZMODE, z16 by the format)
//   END    7  store: the 1024 colour words, the 1024 z words, then a status word (st_last; bit 0 colour written,
//             bit 1 z written), one a clock on st_*
//
// One op a clock. FILL, ZISP and PX read the tile buffer as they leave the FIFO and write it the clock after (stage
// B); a read of the word stage B writes in the same clock takes the written value (the forward polly2-rtl's
// p2_pp_blend calls the P10 forward), so back-to-back pixels on one word never stall. The RAMs are simple dual-port
// with a registered read (p2_tbuf's pattern), one M10K-friendly read and write port each.
module crl_tpe #(
  parameter int FIFO_LG = 4
) (
  input  logic        clk,
  input  logic        rst,
  input  logic        cmd_v,
  output logic        cmd_rdy,
  input  logic [95:0] cmd,
  output logic        st_v,
  output logic        st_last,
  output logic [31:0] st_d,
  output logic        busy
);
  localparam logic [3:0] OP_NOP = 4'd0, OP_BEGIN = 4'd1, OP_FILL = 4'd2, OP_BP = 4'd3, OP_WMASK = 4'd4,
                         OP_ZISP = 4'd5, OP_PX = 4'd6, OP_END = 4'd7;

  // ------------------------------------------------------------------------------------------------ the FIFO
  logic        f_full, f_v, pop;
  logic [95:0] f_d;
  logic [3:0]  hop;
  crl_fifo #(.W(96), .LG(FIFO_LG)) u_fifo (
    .clk(clk), .rst(rst), .push(cmd_v), .d(cmd), .full(f_full), .pop(pop), .v(f_v), .q(f_d)
  );
  assign cmd_rdy = !f_full;
  assign hop     = f_d[95:92];

  typedef enum logic [1:0] { S_RUN, S_CLR, S_STO, S_STAT } st_t;
  st_t         st;
  logic [11:0] cnt;
  assign pop = st == S_RUN && f_v;

  // ------------------------------------------------------------------------------------------------ state
  logic [23:0] zmode, bm, ca, pc, fogc, wmask, cval, zval;
  logic        clr_c, clr_z, cw, zw;

  // ------------------------------------------------------------------------------------------------ tile buffer
  logic [23:0] ramc [1024];
  logic [23:0] ramz [1024];
  logic [9:0]  rd_a, wc_a, wz_a;
  logic [23:0] rc_q, rz_q, wc_d, wz_d;
  logic        wc_en, wz_en;
  assign rd_a = st == S_STO ? cnt[9:0] : f_d[9:0];
  always_ff @(posedge clk) begin
    rc_q <= ramc[rd_a];
    rz_q <= ramz[rd_a];
    if (wc_en) ramc[wc_a] <= wc_d;
    if (wz_en) ramz[wz_a] <= wz_d;
  end

  // ------------------------------------------------------------------------------------------------ stage B
  logic        b_v;
  logic [3:0]  b_op;
  logic [75:0] b;
  logic        fwc, fwz;
  logic [23:0] fwc_d, fwz_d, dst_c, dst_z, nv;
  assign dst_c = fwc ? fwc_d : rc_q;
  assign dst_z = fwz ? fwz_d : rz_q;

  function automatic logic ztest(input logic [2:0] fn, input logic [23:0] z, input logic [23:0] o);
    case (fn)
      3'd0: return 1'b0;
      3'd1: return z < o;
      3'd2: return z == o;
      3'd3: return z <= o;
      3'd4: return z > o;
      3'd5: return z != o;
      3'd6: return z >= o;
      default: return 1'b1;
    endcase
  endfunction

  crl_pe u_pe (
    .fmt(pc[2:0]), .bm(bm), .ca(ca), .fogc(fogc), .src(b[41:10]), .f(b[74:66]), .px(b[0]), .py(b[5]), .dst(dst_c),
    .nv(nv)
  );

  logic        z16, zp;
  logic [23:0] zin, zz;
  always_comb begin
    wc_en = 1'b0;
    wz_en = 1'b0;
    wc_a  = b[9:0];
    wz_a  = b[9:0];
    wc_d  = 24'd0;
    wz_d  = 24'd0;
    zp    = 1'b0;
    z16   = 1'b0;
    zin   = 24'd0;
    zz    = 24'd0;
    if (st == S_CLR) begin
      wc_en = clr_c;
      wz_en = clr_z;
      wc_a  = cnt[9:0];
      wz_a  = cnt[9:0];
      wc_d  = cval;
      wz_d  = zval;
    end else if (b_v) begin
      case (b_op)
        OP_FILL: begin
          wc_en = b[10];
          wz_en = b[11];
          wc_d  = b[35:12];
          wz_d  = b[59:36];
        end
        OP_ZISP: begin
          z16   = b[38];
          zin   = b[33:10];
          zz    = z16 ? {zin[23:8], 8'd0} : zin;
          zp    = ztest(b[36:34], zz, dst_z);
          wz_en = zp && b[37];
          wz_d  = zz;
        end
        OP_PX: begin
          z16   = pc[2:0] == 3'd2;
          zin   = b[65:42];
          zz    = z16 ? {zin[23:8], 8'd0} : zin;
          zp    = !b[75] || ztest(zmode[3:1], zz, dst_z);
          wz_en = b[75] && zp && zmode[4];
          wz_d  = zz;
          wc_en = zp;
          wc_d  = (dst_c & ~wmask) | (nv & wmask);
        end
        default: ;
      endcase
    end
  end

  // ------------------------------------------------------------------------------------------------ the store port
  logic       o_v, o_z, o_last;
  logic [1:0] o_stat;
  assign st_v    = o_v;
  assign st_last = o_last;
  assign st_d    = o_last ? {30'd0, o_stat} : {8'd0, o_z ? rz_q : rc_q};
  assign busy    = f_v || b_v || st != S_RUN || o_v;

  always_ff @(posedge clk) begin
    fwc   <= wc_en && wc_a == rd_a;
    fwz   <= wz_en && wz_a == rd_a;
    fwc_d <= wc_d;
    fwz_d <= wz_d;
    b     <= f_d[75:0];
    b_op  <= hop;
    o_v    <= 1'b0;
    o_last <= 1'b0;
    if (rst) begin
      st    <= S_RUN;
      b_v   <= 1'b0;
      cnt   <= '0;
      cw    <= 1'b0;
      zw    <= 1'b0;
      zmode <= '0;
      bm    <= '0;
      ca    <= '0;
      pc    <= '0;
      fogc  <= '0;
      wmask <= '0;
    end else begin
      b_v <= pop && (hop == OP_FILL || hop == OP_ZISP || hop == OP_PX);
      if (b_v && b_op == OP_PX && wc_en) cw <= 1'b1;
      if (b_v && (b_op == OP_PX || b_op == OP_ZISP) && wz_en) zw <= 1'b1;
      case (st)
        S_RUN:
          if (pop)
            case (hop)
              OP_BEGIN: begin
                cw    <= 1'b0;
                zw    <= 1'b0;
                cval  <= f_d[23:0];
                zval  <= f_d[47:24];
                clr_c <= f_d[48];
                clr_z <= f_d[49];
                cnt   <= '0;
                if (f_d[48] || f_d[49]) st <= S_CLR;
              end
              OP_BP:
                case (f_d[31:24])
                  8'h40: zmode <= f_d[23:0];
                  8'h41: bm <= f_d[23:0];
                  8'h42: ca <= f_d[23:0];
                  8'h43: pc <= f_d[23:0];
                  8'hF2: fogc <= f_d[23:0];
                  default: ;
                endcase
              OP_WMASK: wmask <= f_d[23:0];
              OP_END: begin
                cnt <= '0;
                st  <= S_STO;
              end
              default: ;
            endcase
        S_CLR: begin
          cnt <= cnt + 1'b1;
          if (cnt[9:0] == 10'd1023) st <= S_RUN;
        end
        S_STO: begin
          o_v <= 1'b1;
          o_z <= cnt[10];
          cnt <= cnt + 1'b1;
          if (cnt[10:0] == 11'd2047) st <= S_STAT;
        end
        S_STAT: begin
          o_v    <= 1'b1;
          o_last <= 1'b1;
          o_stat <= {zw, cw};
          st     <= S_RUN;
        end
      endcase
    end
  end
endmodule
