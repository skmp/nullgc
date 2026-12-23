// crl_dsp_cdc: the CPU side's requests from its clock to the DSP's (docs/fpga/DSP.md 6): one at a time. h_v holds we, a, d
// till h_ack (one clock, h_q w/ it). They are kept in registers and only a toggle goes through synchronizers, so the
// other side finds them settled; the answer comes back the same way. irq: a level. 8 to 10 clocks of the slower side.
//   a 0 1 mail to the DSP, 2 3 mail from it, 5 control: crl_dsp_io's, d 15:0
//   a 8: the ROMs' load: d 15:0 the word, 27:16 its address, 28 set: the coefficients'
//   a 9: ARAM written: lines of 64 bytes out of the cache: d 17:0 the first (address / 64), 31:24 how many, 0 all of them
module crl_dsp_cdc (
  input  logic        h_clk,
  input  logic        h_rst,
  input  logic        h_v,
  input  logic        h_we,
  input  logic [3:0]  h_a,
  input  logic [31:0] h_d,
  output logic        h_ack,
  output logic [15:0] h_q,
  output logic        h_irq,
  // the DSP's side: go for a clock, or till iv_rdy
  input  logic        clk,
  input  logic        rst,
  output logic        we,
  output logic        re,
  output logic        ld_we,
  output logic        iv,
  input  logic        iv_rdy,
  output logic [2:0]  a,
  output logic [31:0] d,
  input  logic [15:0] q,
  input  logic        irq
);
  localparam string SYN = "-name SYNCHRONIZER_IDENTIFICATION FORCED";
  // h_clk
  logic        rq, bz, wq;
  logic [3:0]  aq;
  logic [31:0] dq;
  logic [15:0] qq;
  logic        ak;             // clk's
  (* altera_attribute = SYN *) logic [2:0] ha;
  (* altera_attribute = SYN *) logic [1:0] hi;
  assign h_irq = hi[1];
  always_ff @(posedge h_clk) begin
    ha    <= {ha[1:0], ak};
    hi    <= {hi[0], irq};
    h_ack <= bz && ha[2] == rq && !h_ack;
    if (bz && ha[2] == rq) begin
      h_q <= qq;
      bz  <= 1'b0;
    end
    if (h_v && !bz && !h_ack) begin
      rq <= !rq;
      bz <= 1'b1;
      wq <= h_we;
      aq <= h_a;
      dq <= h_d;
    end
    if (h_rst) begin
      rq    <= 1'b0;
      bz    <= 1'b0;
      h_ack <= 1'b0;
      ha    <= '0;
      hi    <= '0;
    end
  end

  // clk
  (* altera_attribute = SYN *) logic [2:0] ds;
  logic       go;
  assign go    = ds[2] != ak;
  assign we    = go && wq && !aq[3];
  assign re    = go && !wq && !aq[3];
  assign ld_we = go && wq && aq[3] && !aq[0];
  assign iv    = go && wq && aq[3] && aq[0];
  assign a     = aq[2:0];
  assign d     = dq;
  always_ff @(posedge clk) begin
    ds <= {ds[1:0], rq};
    if (go && (!iv || iv_rdy)) begin
      ak <= ds[2];
      qq <= q;
    end
    if (rst) begin
      ds <= '0;
      ak <= 1'b0;
    end
  end
endmodule
