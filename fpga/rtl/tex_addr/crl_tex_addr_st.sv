// crl_tex_addr_st: tex_addr's state slots (docs/fpga/RTL.md 4.2, 3.4). BP words of a slot (address << 24 | value)
// land in small memories read by slot, not in flip-flops: GENMODE (stages, indirect stages), IND_MTX, IND_CMD,
// IND_SCALE0/1, IND_REF, TEV_ORDER for the fetch plan (tev_fetch_plan, mdl_tev_setup's fields); the TEX words of
// the 8 maps (MODE0/1, IMAGE0-3) and BP_FIELD_MODE for the requests.
//
// A TEX word marks its map dirty; crl_tex_addr_lvl rebuilds a dirty map's record and level table in the background
// and a request waits while its map is dirty or being built (the caller keeps the record where it reads it). The
// level table is two M10K banks, even and odd levels (256 x 66 each: slot, map, level >> 1), so a request's l0 and
// l1 = l0 + 1 are read in one clock.
// All reads but the level table's are asynchronous (MLAB); the level table's are registered (lv_re).
module crl_tex_addr_st
  import crl_tex_addr_pkg::*;
#(
  parameter int RAM_SZ = 24 * 1024 * 1024
) (
  input  logic        clk,
  input  logic        rst,
  input  logic        bp_v,
  input  logic        bp_h,
  input  logic [1:0]  bp_slot,
  input  logic [31:0] bp_d,
  // the plan (per slot, per stage, per matrix)
  input  logic [1:0]  ps_slot,
  output logic [3:0]  ps_n,       // stages - 1
  output logic [2:0]  ps_nind,    // indirect stages, 0-4
  output logic [23:0] ps_iref,
  output logic [15:0] ps_isc0,
  output logic [15:0] ps_isc1,
  input  logic [5:0]  ss_a,       // slot, stage
  output logic [6:0]  ss_ord,     // map, coord, tex
  output logic [20:0] ss_ic,
  input  logic [3:0]  mx_a,       // slot, matrix
  output logic [71:0] mx_d,       // its 3 words
  // the requests: a map's record as the builder writes it, the dirty maps and the one being built
  output logic        rec_v,
  output logic [4:0]  rec_i,
  output map_t        rec_d,
  output logic [31:0] dirty,
  output logic        b_busy,
  output logic [3:0]  fld,        // BP_FIELD_MODE bit 0 of each slot
  input  logic        lv_re,
  input  logic [7:0]  lv_ae,      // slot, map, level >> 1 (even bank)
  input  logic [7:0]  lv_ao,      // (odd bank)
  output lvl_t        lv_de,
  output lvl_t        lv_do
);
  logic [7:0]  ba;
  logic [23:0] bd;
  logic        w;
  assign ba = bp_d[31:24];
  assign bd = bp_d[23:0];
  assign w  = bp_v && !bp_h;

  // ------------------------------------------------------------------------------------------------ the plan
  (* ramstyle = "MLAB" *) logic [3:0]  gm_n [4];
  logic [2:0]  gm_ni [4];
  logic [23:0] iref [4];
  logic [15:0] isc0 [4], isc1 [4];
  (* ramstyle = "MLAB" *) logic [6:0]  ord_e [32], ord_o [32];
  (* ramstyle = "MLAB" *) logic [20:0] icmd [64];
  (* ramstyle = "MLAB" *) logic [23:0] mtx0 [16], mtx1 [16], mtx2 [16];

  // IND_MTX 0x06 + 3 mi + mc
  logic [1:0]  mi, mc;
  always_comb
    case (ba[3:0])
      4'h6: {mi, mc} = {2'd0, 2'd0};
      4'h7: {mi, mc} = {2'd0, 2'd1};
      4'h8: {mi, mc} = {2'd0, 2'd2};
      4'h9: {mi, mc} = {2'd1, 2'd0};
      4'hA: {mi, mc} = {2'd1, 2'd1};
      4'hB: {mi, mc} = {2'd1, 2'd2};
      4'hC: {mi, mc} = {2'd2, 2'd0};
      4'hD: {mi, mc} = {2'd2, 2'd1};
      default: {mi, mc} = {2'd2, 2'd2};
    endcase

  always_ff @(posedge clk) begin
    if (w) begin
      if (ba == 8'h00) begin
        gm_n[bp_slot]  <= bd[13:10];
        gm_ni[bp_slot] <= bd[18:16] > 3'd4 ? 3'd4 : bd[18:16];
      end
      if (ba == 8'h25) isc0[bp_slot] <= bd[15:0];
      if (ba == 8'h26) isc1[bp_slot] <= bd[15:0];
      if (ba == 8'h27) iref[bp_slot] <= bd;
      if (ba[7:3] == 5'b00101) begin
        ord_e[{bp_slot, ba[2:0]}] <= bd[6:0];
        ord_o[{bp_slot, ba[2:0]}] <= bd[18:12];
      end
      if (ba[7:4] == 4'h1) icmd[{bp_slot, ba[3:0]}] <= bd[20:0];
      if (ba >= 8'h06 && ba <= 8'h0E) begin
        if (mc == 2'd0) mtx0[{bp_slot, mi}] <= bd;
        if (mc == 2'd1) mtx1[{bp_slot, mi}] <= bd;
        if (mc == 2'd2) mtx2[{bp_slot, mi}] <= bd;
      end
    end
  end
  assign ps_n    = gm_n[ps_slot];
  assign ps_nind = gm_ni[ps_slot];
  assign ps_iref = iref[ps_slot];
  assign ps_isc0 = isc0[ps_slot];
  assign ps_isc1 = isc1[ps_slot];
  assign ss_ord  = ss_a[0] ? ord_o[ss_a[5:1]] : ord_e[ss_a[5:1]];
  assign ss_ic   = icmd[ss_a];
  assign mx_d    = {mtx2[mx_a], mtx1[mx_a], mtx0[mx_a]};

  // ------------------------------------------------------------------------------------------------ the maps
  // BP_TX(r, m) = r + (m & 3) + (m >> 2) * 0x20: 0x80-0x9B, 0xA0-0xBB; r = (address >> 2) & 7
  logic        tx;
  logic [2:0]  tr;
  logic [4:0]  ti;
  assign tx = w && ba[7:6] == 2'b10 && ba[4:2] <= 3'd5;
  assign tr = ba[4:2];
  assign ti = {bp_slot, ba[5], ba[1:0]};

  (* ramstyle = "MLAB" *) logic [16:0] tm0 [32];
  (* ramstyle = "MLAB" *) logic [15:0] tm1 [32];
  (* ramstyle = "MLAB" *) logic [11:0] ti0l [32], ti0h [32];
  (* ramstyle = "MLAB" *) logic [10:0] ti3l [32];
  (* ramstyle = "MLAB" *) logic [9:0]  ti3h [32];
  (* ramstyle = "MLAB" *) logic [18:0] ti1 [32];
  (* ramstyle = "MLAB" *) logic [17:0] ti2 [32];
  logic [3:0]  field;
  always_ff @(posedge clk) begin
    if (tx) begin
      if (tr == 3'd0) tm0[ti] <= bd[16:0];
      if (tr == 3'd1) tm1[ti] <= bd[15:0];
      if (tr == 3'd2) begin
        ti0l[ti] <= bd[11:0];
        ti0h[ti] <= bd[23:12];
      end
      if (tr == 3'd3) ti1[ti] <= {bd[21], bd[17:0]};
      if (tr == 3'd4) ti2[ti] <= bd[17:0];
      if (tr == 3'd5) begin
        ti3l[ti] <= bd[10:0];
        ti3h[ti] <= bd[20:11];
      end
    end
    if (w && ba == 8'h68) field[bp_slot] <= bd[0];
    if (rst) field <= '0;
  end
  assign fld = field;

  // dirty maps; the builder takes the lowest one (a word for it while it builds marks it dirty again), picked a
  // clock ahead (b_pv, b_gi: a bit only goes away when the builder takes it, and then it is busy for 14 clocks)
  logic        b_go, b_pv, lw_v;
  logic [4:0]  b_gi, b_idx;
  logic [3:0]  lw_l;
  lvl_t        lw_d;
  assign rec_i = b_idx;
  always_ff @(posedge clk) begin
    b_pv <= dirty != '0;
    for (int i = 31; i >= 0; i--)
      if (dirty[i]) b_gi <= 5'(i);
    if (rst) b_pv <= 1'b0;
  end
  assign b_go = !b_busy && b_pv;
  always_ff @(posedge clk) begin
    if (b_go) dirty[b_gi] <= 1'b0;
    if (tx && tr != 3'd6) dirty[ti] <= 1'b1;
    if (rst) dirty <= '0;
  end

  // the builder reads the words of the map it builds (the address a mux: these stay MLABs, as ramstyle says for
  // Quartus; yosys would move a bare address register into an M10K, and so a memory read only into registers
  // that is wider than 15 bits: IMAGE0 and IMAGE3 are kept in halves); IMAGE1 keeps bits 0-17 and 21, IMAGE3 0-20
  logic [4:0] b_ra;
  assign b_ra = b_busy ? b_idx : 5'd0;
  crl_tex_addr_lvl #(.RAM_SZ(RAM_SZ)) u_lvl (
    .clk(clk), .rst(rst), .go(b_go), .gi(b_gi), .idx(b_idx), .m0(tm0[b_ra]), .m1(tm1[b_ra]),
    .i0({ti0h[b_ra], ti0l[b_ra]}), .i1({ti1[b_ra][18], 3'd0, ti1[b_ra][17:0]}), .i2(ti2[b_ra]),
    .i3({3'd0, ti3h[b_ra], ti3l[b_ra]}), .busy(b_busy), .lw_v(lw_v), .lw_l(lw_l), .lw_d(lw_d), .rec_v(rec_v),
    .rec_d(rec_d)
  );

  // the level table: even and odd banks
  crl_sdp #(.W($bits(lvl_t)), .D(256)) u_lve (
    .clk(clk), .we(lw_v && !lw_l[0]), .wa({b_idx, lw_l[3:1]}), .wd(lw_d), .re(lv_re), .ra(lv_ae), .rd(lv_de)
  );
  crl_sdp #(.W($bits(lvl_t)), .D(256)) u_lvo (
    .clk(clk), .we(lw_v && lw_l[0]), .wa({b_idx, lw_l[3:1]}), .wd(lw_d), .re(lv_re), .ra(lv_ao), .rd(lv_do)
  );
endmodule
