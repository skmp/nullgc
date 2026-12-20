// crl_cp_seq: the tile sequencer (docs/fpga/RTL.md 4.9, 4.12, 6.12; COMMANDS.md 9), a process of its own that never
// waits for the ref issue. For tile k of the table: (1) the PE's other buffer free (the previous STORE's te_tbf); (2)
// BEGIN w/ tc_cc = CPEND && CMASK == 0xFFFFFF, tc_cv = CVAL, tc_zc = ZPEND, tc_zv = ZVAL, the PE's busy fallen, then
// LOAD w/ te_c = !tc_cc, te_cm = CPEND ? CMASK : 0, te_cv = CVAL, te_z = !ZPEND (none when neither plane is read) and
// its te_tbf: the tile is loaded (ld_cnt, the issuer's refs may go); (4) SWAP (n_sw counts them: tile j has retired
// once n_sw >= j + 2); (5) STORE tile k - 1 w/ te_c 1, te_z = !ZDEAD (the tile wholly inside the segment's rect, the
// bottom tiles ending at y 527), and at its te_done CPEND &= !te_sc, ZPEND &= !te_sz. After the last tile the drain
// tile D: a SWAP once the STORE before it is done w/ tb (its eot comes from the issuer), then the last STORE; done at
// that STORE's te_done. The tile's state is the tile state RAM's (crl_cp's tsx: read at Q_RD, the only read in a
// segment, held until the next); a STORE writes only the pending bits (the RAM's fields have their own write enables).
// te_cm / te_cv / te_zv come from the same output (crl_cp).
module crl_cp_seq
  import crl_cp_pkg::*;
(
  input  logic        clk,
  input  logic        rst,
  input  logic        go,
  input  logic        start,
  input  logic        zdead,
  input  logic [9:0]  zx0, zy0, zx1, zy1,
  input  logic        tq_v,
  output logic        tq_pop,
  input  logic [8:0]  tq_t,
  input  logic [9:0]  tq_xy,
  input  logic        tq_last,
  // tile state ram (TS_LAT 2) ; the write : the pending bits
  output logic        ts_re,
  output logic [8:0]  ts_ra,
  input  logic [73:0] ts_rd,
  output logic        ts_we,
  output logic [8:0]  ts_wa,
  output logic [1:0]  ts_wd,
  // pe tile commands
  output logic        tc_v,
  input  logic        tc_rdy,
  output logic        tc_swap,
  output logic        tc_cc,
  output logic        tc_zc,
  output logic [23:0] tc_cv,
  output logic [23:0] tc_zv,
  input  logic        busy,
  // tile engine
  output logic        te_v,
  input  logic        te_rdy,
  output logic [1:0]  te_op,
  output logic [8:0]  te_t,
  output logic        te_c,
  output logic        te_z,
  input  logic        te_tbf,
  input  logic        te_done,
  input  logic        te_sc,
  input  logic        te_sz,
  output logic [9:0]  ld_cnt,
  output logic [9:0]  n_sw,
  output logic        done,
  output logic        p_tile   // PERF 2
);
  typedef enum logic [3:0] {Q_IDLE, Q_T, Q_FREE, Q_RD, Q_BEG, Q_BW, Q_LD, Q_LW, Q_SW, Q_ST, Q_DSW, Q_DST, Q_DW} st_t;
  st_t         st;
  logic        ofree, have, lastt, spend;
  logic [8:0]  t, pt, stt;
  logic [1:0]  ps, sts;     // the previous tile's pending bits , the STORE's
  logic [1:0]  rc;
  // the tile's pending state
  logic        cpend, zpend, cc;
  logic [23:0] cmask, cval, zval;
  assign {zval, cval, cmask, zpend, cpend} = ts_rd;
  assign cc = cpend && cmask == 24'hFFFFFF;
  // ZDEAD : tile pt wholly inside the rect ; in tiles (the segment's , at start) : tx >= ceil(zx0 / 32) , tx <
  // (zx1 + 1) / 32 , the same in y but for the bottom tiles (ty 16 , ending at y 527)
  logic [9:0]  xy, pxy;
  logic [5:0]  txa, txc, tya, tyc;
  logic        y16, dead;
  assign dead = zdead && 6'(pxy[4:0]) >= txa && 6'(pxy[4:0]) < txc && 6'(pxy[9:5]) >= tya &&
                (pxy[9:5] == 5'd16 ? y16 : 6'(pxy[9:5]) < tyc);

  assign tq_pop  = st == Q_T && tq_v && go;
  assign ts_re   = st == Q_RD && rc == 0;
  assign ts_ra   = t;
  // the drain tile's SWAP makes the other buffer the render one: after the last tile's STORE is done w/ tb (ofree)
  assign tc_v    = go && (st == Q_BEG || st == Q_SW || (st == Q_DSW && ofree));
  assign tc_swap = st != Q_BEG;
  assign tc_cc   = cc;
  assign tc_zc   = zpend;
  assign tc_cv   = cval;
  assign tc_zv   = zval;
  assign te_v    = go && (st == Q_LD || (st == Q_ST && have) || st == Q_DST);
  logic tk, sop;
  assign tk      = te_v && te_rdy;
  assign te_op   = st == Q_LD ? 2'd0 : 2'd1;
  assign te_t    = st == Q_LD ? t : pt;
  assign te_c    = st == Q_LD ? !cc : 1'b1;
  assign te_z    = st == Q_LD ? !zpend : !dead;
  // a STORE's te_done : its tile's pending bits , cleared for the planes it wrote
  assign ts_we   = spend && te_done;
  assign ts_wa   = stt;
  assign ts_wd   = {sts[1] && !te_sz, sts[0] && !te_sc};

  always_ff @(posedge clk) begin
    if (rst) begin
      st     <= Q_IDLE;
      ofree  <= 1'b1;
      spend  <= 1'b0;
      done   <= 1'b0;
      ld_cnt <= '0;
      n_sw   <= '0;
      have   <= 1'b0;
      p_tile <= 1'b0;
      rc     <= '0;
      sop    <= 1'b0;
    end else begin
      p_tile <= 1'b0;
      if (tk) sop <= te_op == 2'd1;
      if (te_tbf && sop) ofree <= 1'b1;
      if (spend && te_done) spend <= 1'b0;
      case (st)
        Q_IDLE:
          if (start) begin
            txa    <= 6'((11'(zx0) + 11'd31) >> 5);
            txc    <= 6'((11'(zx1) + 11'd1) >> 5);
            tya    <= 6'((11'(zy0) + 11'd31) >> 5);
            tyc    <= 6'((11'(zy1) + 11'd1) >> 5);
            y16    <= zy1 >= 10'd527;
            ld_cnt <= '0;
            n_sw   <= '0;
            have   <= 1'b0;
            done   <= 1'b0;
            st     <= Q_T;
          end
        Q_T:
          if (tq_pop) begin
            t     <= tq_t;
            xy    <= tq_xy;
            lastt <= tq_last;
            st    <= Q_FREE;
          end
        Q_FREE:
          if (ofree && go) begin
            st <= Q_RD;
            rc <= '0;
          end
        Q_RD: begin
          rc <= rc + 2'd1;
          if (rc == 2'd3) st <= Q_BEG;
        end
        Q_BEG:
          if (tc_v && tc_rdy) begin
            st <= Q_BW;
            rc <= '0;
            p_tile <= 1'b1;
          end
        Q_BW: begin
          if (rc != 2'd2) rc <= rc + 2'd1;
          else if (!busy) st <= !cc || !zpend ? Q_LD : Q_SW;
          if (rc == 2'd2 && !busy && cc && zpend) ld_cnt <= ld_cnt + 10'd1;
        end
        Q_LD: if (tk) st <= Q_LW;
        Q_LW:
          if (te_tbf) begin
            ld_cnt <= ld_cnt + 10'd1;
            st     <= Q_SW;
          end
        Q_SW:
          if (tc_v && tc_rdy) begin
            n_sw <= n_sw + 10'd1;
            st   <= Q_ST;
          end
        Q_ST:
          if (!have || tk) begin
            if (have) begin
              ofree <= 1'b0;
              spend <= 1'b1;
              stt   <= pt;
              sts   <= ps;
            end
            have <= 1'b1;
            pt   <= t;
            pxy  <= xy;
            ps   <= ts_rd[1:0];
            st   <= lastt ? Q_DSW : Q_T;
          end
        Q_DSW:
          if (tc_v && tc_rdy) begin
            n_sw <= n_sw + 10'd1;
            st   <= Q_DST;
          end
        Q_DST:
          if (tk) begin
            ofree <= 1'b0;
            spend <= 1'b1;
            stt   <= pt;
            sts   <= ps;
            st    <= Q_DW;
          end
        Q_DW:
          if (!spend) begin
            done <= 1'b1;
            st   <= Q_IDLE;
          end
        default: st <= Q_IDLE;
      endcase
    end
  end
endmodule
