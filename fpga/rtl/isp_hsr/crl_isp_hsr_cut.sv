// crl_isp_hsr_cut: the cutter (COMMANDS.md 6.3 close, mdl_isp.cpp close_batch): a closed tag buffer -> spans, for
// every batch index b then every quad row r the prim b wrote (its row mask, kept with its setup slot in the rm
// table when the prim ended), the row's pixels whose tag is b: the model's order exactly. A span a clock; an
// (b, r) whose pixels later prims of the batch took is dropped (a clock lost; never the last one, which no later
// prim can hide). An ordered prim is a buffer with one index. The last span of a buffer carries last_batch (batch)
// or last_prim (ordered), and eot when the buffer closed at the end of the tile; an eot marker (ep) is a span of its
// own with an empty mask.
//   k0  iterator: (b, r) from the row mask, the next index's rm table word (MLAB, async) when the mask runs out
//   k1  tag buffer row read (x copy)
//   k2  the row's 64 tags against b: mask, fog bits of the quads (or of the matching pixels)
//   k3  span word, pixel count -> span queue (empty spans dropped)
// Issues only with room in the queue, so k1 - k3 never stall.
// after polly2-rtl polly2-core/rtl/spanner/spanner_v2.sv (spans from the tag buffer, an engine of its own)
module crl_isp_hsr_cut #(
  parameter int TW = 9
) (
  input  logic            clk,
  input  logic            rst,
  // rm table: at a prim's end, {slot, prim, row mask} of index rw_i in buffer rw_b
  input  logic            rw_v,
  input  logic            rw_b,
  input  logic [4:0]      rw_i,
  input  logic [15:0]     rw_rm,
  input  logic [5:0]      rw_prim,
  input  logic [1:0]      rw_slot,
  // closed buffers, their last index, ordered, PEZ (ordered ones), eot, tile
  input  logic [1:0]      cl,
  input  logic [1:0][4:0] d_n,
  input  logic [1:0]      d_ord,
  input  logic [1:0]      d_pez,
  input  logic [1:0]      d_eot,
  input  logic [1:0][TW-1:0] d_tile,
  output logic            done_v,
  output logic            done_b,
  output logic            act,
  // eot marker
  input  logic            ep,
  input  logic [TW-1:0]   ep_tile,
  output logic            ep_take,
  // tag buffer
  output logic            c_re,
  output logic            c_b,
  output logic [3:0]      c_r,
  input  logic [639:0]    c_rd,
  input  logic [7:0]      c_t,
  // span queue
  input  logic            room,
  output logic            push,
  output logic [158+TW:0] sd,
  output logic            busy   // a buffer or marker in k0 .. k3
);
  // ------------------------------------------------------------------------------------------------ k0
  (* ramstyle = "MLAB, no_rw_check" *) logic [23:0] rmt [64];  // async read: an MLAB (Quartus: registers w/o it)
  logic [23:0] nx;
  logic        cb, ord, pez, eot, one, iss, mk;
  logic [4:0]  b, b1, n;
  logic [15:0] rem, rn;  // rn: rem w/o its lowest bit
  logic [5:0]  pr;
  logic [1:0]  sl;
  logic [TW-1:0] tile;
  logic [3:0]  r;

  always_ff @(posedge clk)
    if (rw_v) rmt[{rw_b, rw_i}] <= {rw_slot, rw_prim, rw_rm};
  assign nx = rmt[{cb, act ? b1 : 5'd0}];

  always_comb begin
    r = '0;
    for (int i = 15; i >= 0; i--)
      if (rem[i]) r = 4'(i);
  end
  assign one     = rn == '0;
  assign iss     = act && room;
  assign mk      = !act && ep && room;
  assign ep_take = mk;

  always_ff @(posedge clk) begin
    if (rst) begin
      act <= 1'b0;
      cb  <= 1'b0;
    end else if (!act) begin
      if (!ep && cl[cb]) begin
        act  <= 1'b1;
        b    <= '0;
        b1   <= 5'd1;
        n    <= d_n[cb];
        {sl, pr, rem} <= nx;
        rn   <= nx[15:0] & (nx[15:0] - 16'd1);
        ord  <= d_ord[cb];
        pez  <= d_pez[cb];
        eot  <= d_eot[cb];
        tile <= d_tile[cb];
      end
    end else if (iss) begin
      if (!one) begin
        rem <= rn;
        rn  <= rn & (rn - 16'd1);
      end
      else if (b == n) begin
        act <= 1'b0;
        cb  <= !cb;
      end else begin
        b  <= b1;
        b1 <= b1 + 5'd1;
        {sl, pr, rem} <= nx;
        rn <= nx[15:0] & (nx[15:0] - 16'd1);
      end
    end
  end

  // ------------------------------------------------------------------------------------------------ k1
  logic       v1, mk1, last1, eot1, ord1, pez1;
  logic [4:0] b_1;
  logic [5:0] pr1;
  logic [1:0] sl1;
  logic [TW-1:0] tile1;

  always_ff @(posedge clk) begin
    if (rst) v1 <= 1'b0;
    else v1 <= iss || mk;
    mk1   <= mk;
    c_b   <= cb;
    c_r   <= r;
    b_1   <= b;
    last1 <= iss && one && b == n;
    eot1  <= mk || eot;
    ord1  <= ord;
    pez1  <= !mk && pez;
    pr1   <= pr;
    sl1   <= sl;
    tile1 <= mk ? ep_tile : tile;
  end
  assign c_re   = v1 && !mk1;
  assign done_v = v1 && last1;
  assign done_b = c_b;

  // ------------------------------------------------------------------------------------------------ k2
  logic        v2, mk2, last2, eot2, ord2, pez2;
  logic [4:0]  b_2;
  logic [5:0]  pr2;
  logic [1:0]  sl2;
  logic [TW-1:0] tile2;
  logic [3:0]  r2;
  logic [63:0] mt, fm;

  always_ff @(posedge clk) begin
    if (rst) v2 <= 1'b0;
    else v2 <= v1;
    {mk2, last2, eot2, ord2, pez2, b_2, pr2, sl2, tile2, r2} <= {mk1, last1, eot1, ord1, pez1, b_1, pr1, sl1, tile1, c_r};
  end

  always_comb begin
    fm = '0;
    for (int p = 0; p < 64; p++) begin
      logic [9:0] f;
      f     = c_rd[40 * ((p >> 5) * 8 + ((p & 31) >> 2)) + 10 * (p & 3) +: 10];
      mt[p] = !mk2 && c_t[(p & 31) >> 2] && f[0] && f[5:1] == b_2;
      if (mt[p]) fm[((p & 31) >> 1) * 4 +: 4] = fm[((p & 31) >> 1) * 4 +: 4] | f[9:6];
    end
  end

  // ------------------------------------------------------------------------------------------------ k3
  logic        v3, lb3, lp3, eot3, pez3;
  logic [5:0]  pr3;
  logic [1:0]  sl3;
  logic [TW-1:0] tile3;
  logic [3:0]  r3;
  logic [63:0] mt3, fm3;
  logic [4:0]  px0, px1, px2;
  logic [3:0]  g [8], g3 [8];

  // the pixel count: 8 pixel groups in k2, in k3 their sum as three terms (the queue's RAM takes them w/o a register in
  // front of it: one adder there, the queue adds the three)
  always_comb
    for (int j = 0; j < 8; j++) begin
      g[j] = '0;
      for (int i = 0; i < 8; i++) g[j] = g[j] + {3'd0, mt[8 * j + i]};
    end

  always_ff @(posedge clk) begin
    if (rst) v3 <= 1'b0;
    else v3 <= v2;
    lb3   <= last2 && !ord2;
    lp3   <= last2 && ord2;
    eot3  <= mk2 || (last2 && eot2);
    pez3  <= pez2;
    pr3   <= pr2;
    sl3   <= sl2;
    tile3 <= tile2;
    r3    <= r2;
    mt3   <= mt;
    fm3   <= fm;
    g3    <= g;
  end
  assign px0 = 5'(g3[0]) + 5'(g3[1]) + 5'(g3[2]);
  assign px1 = 5'(g3[3]) + 5'(g3[4]) + 5'(g3[5]);
  assign px2 = 5'(g3[6]) + 5'(g3[7]);
  assign push = v3 && (mt3 != '0 || eot3);
  assign sd   = {px0, px1, px2, fm3, lp3, eot3, lb3, pez3, mt3, r3, tile3, sl3, pr3};
  assign busy = act || v1 || v2 || v3;
`ifndef SYNTHESIS
  logic seen;  // a reset was (the registers are random before it)
  initial seen = 1'b0;
  always_ff @(posedge clk)
    if (rst) seen <= 1'b1;
    else if (seen && v3 && 7'(px0) + 7'(px1) + 7'(px2) != 7'($countones(mt3))) $error("crl_isp_hsr_cut: the pixel count");
`endif
endmodule
