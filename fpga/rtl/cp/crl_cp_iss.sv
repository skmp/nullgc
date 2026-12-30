// crl_cp_iss: the prim refs to isp_raster (docs/fpga/RTL.md 6.1, 6.12). In ref order, a ref leaves once its record is
// in both setup stores, its state slot is loaded and its tile is loaded (the sequencer's count); after a tile's last
// ref its eot (pf_eot, no prim), after the table's last tile the drain tile D's eot.
// What is done, in ref order (the spans and the quads leave the isp prim by prim, a setup slot is a ref's place in the
// ring): tsp_att reads the setup of slot p: every slot before it is free (fr_p); the PE takes a quad of slot p: every ref
// before it is done w/ its state (dn). Refs w/o a pixel are passed over by the next one; what is left when the front / the
// pipe is seen idle w/ no word in the output register (2 clocks after the last word taken, so that the idle reflects it) is
// done too: the units' idles are ANDed all over the chip and taken here in a register first (fi_r, pi_r), so what is tested w/ them
// is what stood in that clock as well (gc a clock more, no word out since). 64 or more refs w/o a pixel in a row leave dn a round short, never ahead: near holds the issue before crl_cp_st's
// compares could wrap, until the pipe is idle. A wait (for a slot, setup or state, or for near) needs a pf_flush only when nothing
// but the isp's open batch is left (batch_only): closing it earlier costs hidden pixels.
module crl_cp_iss #(
  parameter int SETUP_SLOTS = 64,
  parameter int TYW         = 5,
  parameter int LS         = $clog2(SETUP_SLOTS)
) (
  input  logic        clk,
  input  logic        rst,
  input  logic        go,
  input  logic        iq_v,
  input  logic [29:0] iq_d,      // {pslot 6 , sslot 2 , txy 10 , k 9 , lr , lt , 1'b0}
  output logic        iq_full,
  input  logic [7:0]  wr_cnt,
  input  logic [3:0]  loading,
  input  logic [9:0]  ld_cnt,
  output logic        pf_v,
  input  logic        pf_rdy,
  output logic [5:0]  pf_prim,
  output logic [1:0]  pf_slot,
  output logic [4+TYW:0] pf_tile,
  output logic        pf_eot,
  output logic        pf_flush,
  input  logic        front_idle,
  input  logic        pipe_idle,
  input  logic        batch_only,
  input  logic        sd_req,
  input  logic        sr_go,     // no ref waits for its state slot
  output logic [6:0]  fr_p,
  input  logic        sb_re,     // tsp_att reads the setup of slot sb_p
  input  logic [5:0]  sb_p,
  input  logic        pe_v,      // the PE takes a quad of slot pe_p
  input  logic [5:0]  pe_p,
  output logic [7:0]  dn,        // refs done w/ their state
  input  logic        dr_req,
  output logic        pidle,     // pipe_idle a clock old
  output logic        idle,
  output logic        p_ref,     // PERF 3
  output logic        p_sdrain,  // PERF 28
  output logic        p_dclk     // PERF 30 (setup drains)
);
  logic        h_v;
  logic [29:0] h;
  logic [7:0]  ic;
  logic [7:0]  ip;
  logic        eot_p, d_p, fl_s;
  logic [9:0]  et;
  logic [1:0]  gc;
  logic        fr, go_r, go_f;
  logic        near;       // the refs not done : few enough for dn's compares (crl_cp_st's lst)
  logic        sb_r, pe_r, bo_r, fi_r, pi_r;
  logic [5:0]  sb_q, pe_q;
  // the steps mod SETUP_SLOTS , wires of their own : sv2v drops the inner of two nested casts (the subtraction gets the outer's width)
  logic [LS-1:0] fr_s, dn_s;
  assign fr_s = sb_q[LS-1:0] - fr_p[LS-1:0];
  assign dn_s = pe_q[LS-1:0] - dn[LS-1:0];
  assign fr   = !pf_v || pf_rdy;
  assign go_r = go && h_v && !eot_p && !d_p && ic != wr_cnt && !loading[h[23:22]] && ld_cnt > {1'b0, h[11:3]} && fr && near;
  assign go_f = go && (h_v ? !near : (sd_req && sr_go || dr_req)) && !fl_s && !eot_p && !d_p && !pf_v && !gc[1] && bo_r;
  assign pidle = pi_r;
  crl_fifo #(.W(30), .LG(4)) u_q (.clk, .rst, .push(iq_v), .d(iq_d), .full(iq_full), .pop(go_r), .v(h_v), .q(h));

  always_ff @(posedge clk) begin
    near <= 8'(ip - dn) < 8'd92;
    sb_q <= sb_p;
    pe_q <= pe_p;
    sb_r <= !rst && sb_re;
    pe_r <= !rst && pe_v;
    bo_r <= batch_only;
    fi_r <= !rst && front_idle;
    pi_r <= !rst && pipe_idle;
    if (rst) begin
      pf_v     <= 1'b0;
      ic       <= '0;
      ip       <= '0;
      fr_p     <= '0;
      dn       <= '0;
      eot_p    <= 1'b0;
      d_p      <= 1'b0;
      fl_s     <= 1'b0;
      gc       <= '0;
      p_ref    <= 1'b0;
      p_sdrain <= 1'b0;
      p_dclk   <= 1'b0;
    end else begin
      p_ref    <= 1'b0;
      p_sdrain <= go_f && !h_v && !dr_req;
      p_dclk   <= sd_req && sr_go && !h_v;
      if (pf_v && pf_rdy) begin
        pf_v <= 1'b0;
        gc   <= 2'd3;
      end else if (gc != 0) gc <= gc - 2'd1;
      if (go_r) begin
        pf_v     <= 1'b1;
        pf_prim  <= h[29:24];
        pf_slot  <= h[23:22];
        pf_tile  <= (5 + TYW)'(h[21:12]);
        pf_eot   <= 1'b0;
        pf_flush <= 1'b0;
        ic       <= ic + 8'd1;
        ip       <= ip + 8'd1;
        p_ref    <= 1'b1;
        eot_p    <= h[2];
        d_p      <= h[2] && h[1];
        et       <= h[21:12];
      end else if (eot_p && fr && go) begin
        pf_v     <= 1'b1;
        pf_tile  <= (5 + TYW)'(et);
        pf_eot   <= 1'b1;
        pf_flush <= 1'b0;
        eot_p    <= 1'b0;
      end else if (d_p && fr && go) begin
        pf_v     <= 1'b1;
        pf_tile  <= (5 + TYW)'(et);
        pf_eot   <= 1'b1;
        pf_flush <= 1'b0;
        d_p      <= 1'b0;
      end else if (go_f) begin
        pf_v     <= 1'b1;
        pf_eot   <= 1'b0;
        pf_flush <= 1'b1;
        fl_s     <= 1'b1;
      end
      if (!sd_req && !dr_req && near || go_r) fl_s <= 1'b0;
      // every issued slot is free when the front was idle w/ nothing in the output register (nor since : ip stands)
      if (sb_r) fr_p <= fr_p + 7'(fr_s);
      if (fi_r && !pf_v && gc == 0 && !sb_re && !sb_r) fr_p <= ip[6:0];
      if (pe_r) dn <= dn + 8'(dn_s);
      if (pi_r && !pf_v && gc == 0 && !pe_v && !pe_r) dn <= ip;
    end
  end
  assign idle = !h_v && !pf_v && !eot_p && !d_p;
`ifndef SYNTHESIS
  // the idles taken a clock old : all was so in the idle's own clock (gc 1 : the word out taken 2 clocks before) , no ref issued since
  logic       seen, fi_g, pi_g;  // seen : a reset was (the registers are random before it)
  logic [7:0] ip_g;
  initial seen = 1'b0;
  always_ff @(posedge clk) begin
    if (rst) seen <= 1'b1;
    fi_g <= front_idle && !pf_v && !gc[1] && !sb_re;
    pi_g <= pipe_idle && !pf_v && !gc[1] && !pe_v;
    ip_g <= ip;
    if (seen && !rst && fi_r && !pf_v && gc == 0 && !sb_re && !sb_r && !(fi_g && ip == ip_g)) $error("crl_cp_iss: slots freed w/o the front idle");
    if (seen && !rst && pi_r && !pf_v && gc == 0 && !pe_v && !pe_r && !(pi_g && ip == ip_g)) $error("crl_cp_iss: refs done w/o the pipe idle");
  end
`endif
endmodule
