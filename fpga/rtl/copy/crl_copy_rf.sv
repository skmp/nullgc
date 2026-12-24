// crl_copy_rf: the copy's row file (docs/fpga/RTL.md 6.11): 4 slots of a source row, 9 pairs each (pair m: pixels x0 +
// 16 g - 2 + 2 m and the next; pair 0 is the pixel before the strip), and its writer. The writer takes a load's beats
// from the read FIFO in order, pair by pair: a pixel past the EFB's right edge is pixel 639 (the last beat's word 3),
// each pixel w/ its tile's pending clear merged ((w & ~M) | (V & M), the fetcher's set: colour CMASK / CVAL w/ CPEND, z
// ZVAL w/ ZPEND, mdl_efb_rd). A slot is written once the decisions that read its old row are past the walker's S0.
// Reads: 3 async ports (the taps), an MLAB copy each (crl_copy_ar). The write is registered (a clock later: the FIFO
// head's x to the pair's data was a critical route), and rf_lseq w/ it.
module crl_copy_rf (
  input  logic              clk,
  input  logic              rst,
  input  logic              go,
  input  logic              lr_v,
  input  logic [34:0]       lr_d,     // {wait_v, wait 8, set, slot 2, nb 3, fb 8, xs - 2 (12, signed)}
  output logic              lr_pop,
  input  logic [1:0][95:0]  sets,     // {VB, MB, VA, MA}
  input  logic              fq_v,
  input  logic [127:0]      fq_d,
  output logic              fq_pop,
  input  logic [7:0]        w_dseq,
  output logic [7:0]        rf_lseq,
  input  logic [2:0][5:0]   ra,
  output logic [2:0][47:0]  rd
);
  logic        wv;
  logic [7:0]  wt;
  logic        st;
  logic [1:0]  sl;
  logic [2:0]  nb;
  logic [7:0]  fb;
  logic [11:0] xm;
  assign {wv, wt, st, sl, nb, fb, xm} = lr_d;

  logic [3:0]  m;
  logic [2:0]  hb;
  logic [12:0] x;
  logic [2:0]  bi;
  logic        hi, lo, ok, wr;
  logic [1:0][23:0] pr;
  logic [95:0] s;
  always_comb begin
    x  = 13'(signed'(xm)) + {8'd0, m, 1'b0};  // the - 2 in the fetcher: this sum ends in the FIFO's count
    hi = $signed(x) > 13'sd639;
    lo = $signed(x) < 0;
    if (hi) bi = nb - 3'd1;
    else if (lo) bi = 3'd0;
    else bi = 3'(x[9:2] - fb);
    ok = lr_v && fq_v && (!wv || $signed(w_dseq - wt) > 0);
    wr = ok && hb == bi;
    s  = sets[st];
    if (hi) pr = {fq_d[119:96], fq_d[119:96]};
    else if (x[1]) pr = {fq_d[119:96], fq_d[87:64]};
    else pr = {fq_d[55:32], fq_d[23:0]};
    // the pair's tile: A (the first beat's) or B
    for (int k = 0; k < 2; k++)
      if (hi || x[9:5] != fb[7:3]) pr[k] = (pr[k] & ~s[71:48]) | (s[95:72] & s[71:48]);
      else pr[k] = (pr[k] & ~s[23:0]) | (s[47:24] & s[23:0]);
    fq_pop = ok && (hb != bi || m == 4'd8);
    lr_pop = wr && m == 4'd8;
  end

  logic [7:0]       lseq;
  logic             w_e;
  logic [5:0]       w_a;
  logic [1:0][23:0] w_d;
  always_ff @(posedge clk) begin
    w_e     <= !rst && wr;
    w_a     <= {sl, m};
    w_d     <= pr;
    rf_lseq <= lseq;
    if (rst || go) begin
      m       <= '0;
      hb      <= '0;
      lseq    <= '0;
      rf_lseq <= '0;
    end else if (ok) begin
      if (!wr) hb <= hb + 3'd1;
      else if (m == 4'd8) begin
        m    <= '0;
        hb   <= '0;
        lseq <= lseq + 8'd1;
      end else m <= m + 4'd1;
    end
  end

  genvar gv_k;
  generate
  for (gv_k = 0; gv_k < 3; gv_k++) begin : g_m
    crl_copy_ar #(.W(48), .D(64)) u_m (.clk(clk), .we(w_e), .wa(w_a), .wd(w_d), .ra(ra[gv_k]), .rd(rd[gv_k]));
  end
  endgenerate

`ifndef SYNTHESIS
  logic trc;
  initial trc = $test$plusargs("trace");
  always_ff @(posedge clk)
    if (trc && wr)
      $display("rf: load %0d slot %0d set %0d x %0d m %0d beat %0d : %012x  sets %024x wait %0d %0d dseq %0d", lseq,
               sl, st, $signed(x), m, bi, pr, s, wv, wt, w_dseq);
  always_ff @(posedge clk)
    if (!rst && ok && hb > bi) $error("crl_copy_rf: beat %0d past the pair's %0d", hb, bi);
`endif
endmodule
