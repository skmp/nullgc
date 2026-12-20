// crl_cp_iss: the prim refs to isp_raster (docs/fpga/RTL.md 6.1, 6.12). In ref order, a ref leaves once its record is
// in both setup stores, its state slot is loaded and its tile is loaded (the sequencer's count); after a tile's last
// ref its eot (pf_eot, no prim), after the table's last tile the drain tile D's eot. Drains (a setup slot or a state
// slot needed): once every earlier ref is out, a pf_flush (isp_hsr closes its batch), then dr_ok when the pipe is seen
// idle. Setup slots: every issued slot is free once front_idle is seen with no word in the output register (2 clocks
// after the last word taken, so that the idle reflects it).
module crl_cp_iss #(
  parameter int SETUP_SLOTS = 64,
  parameter int TYW         = 5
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
  input  logic        sd_req,
  output logic [6:0]  fr_p,
  input  logic        dr_req,
  output logic        dr_ok,
  output logic        idle,
  output logic        p_ref,     // PERF 3
  output logic        p_sdrain,  // PERF 28
  output logic        p_dclk     // PERF 30 (setup drains)
);
  logic        h_v;
  logic [29:0] h;
  logic [7:0]  ic;
  logic [6:0]  ip;
  logic        eot_p, d_p, fl_s, sd_d;
  logic [9:0]  et;
  logic [1:0]  gc;
  logic        fr, go_r, go_f;
  assign fr   = !pf_v || pf_rdy;
  assign go_r = go && h_v && !eot_p && !d_p && ic != wr_cnt && !loading[h[23:22]] && ld_cnt > {1'b0, h[11:3]} && fr;
  assign go_f = go && (sd_req || dr_req) && !fl_s && !h_v && !eot_p && !d_p && fr;
  crl_fifo #(.W(30), .LG(4)) u_q (.clk, .rst, .push(iq_v), .d(iq_d), .full(iq_full), .pop(go_r), .v(h_v), .q(h));
  assign dr_ok = dr_req && fl_s && !h_v && !pf_v && gc == 0;

  always_ff @(posedge clk) begin
    if (rst) begin
      pf_v     <= 1'b0;
      ic       <= '0;
      ip       <= '0;
      fr_p     <= '0;
      eot_p    <= 1'b0;
      d_p      <= 1'b0;
      fl_s     <= 1'b0;
      sd_d     <= 1'b0;
      gc       <= '0;
      p_ref    <= 1'b0;
      p_sdrain <= 1'b0;
      p_dclk   <= 1'b0;
    end else begin
      p_ref    <= 1'b0;
      p_sdrain <= sd_req && !sd_d;
      p_dclk   <= sd_req;
      sd_d     <= sd_req;
      if (pf_v && pf_rdy) begin
        pf_v <= 1'b0;
        gc   <= 2'd2;
      end else if (gc != 0) gc <= gc - 2'd1;
      if (go_r) begin
        pf_v     <= 1'b1;
        pf_prim  <= h[29:24];
        pf_slot  <= h[23:22];
        pf_tile  <= (5 + TYW)'(h[21:12]);
        pf_eot   <= 1'b0;
        pf_flush <= 1'b0;
        ic       <= ic + 8'd1;
        ip       <= ip + 7'd1;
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
      if (!sd_req && !dr_req) fl_s <= 1'b0;
      // every issued slot is free when the front is idle w/ nothing in the output register
      if (front_idle && !pf_v && gc == 0) fr_p <= ip;
    end
  end
  assign idle = !h_v && !pf_v && !eot_p && !d_p;
endmodule
