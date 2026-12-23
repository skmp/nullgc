// crl_dsp_cdc: the CPU side's requests from its clock to the DSP's (docs/fpga/DSP.md 6): one at a time. h_v holds we, a, d
// till h_ack (one clock, h_q w/ it). They are kept in registers and only a toggle goes through synchronizers, so the
// other side finds them settled; the answer comes back the same way. irq: a level. 8 to 10 clocks of the slower side.
//   a 0 1 mail to the DSP, 2 3 mail from it, 5 control: crl_dsp_io's, d 15:0
//   a 8: the ROMs' load: d 15:0 the word, 27:16 its address, 28 set: the coefficients'
//   a 9: ARAM written: lines of 64 bytes out of the cache: d 17:0 the first (address / 64), 31:24 how many, 0 all of them
//   a 6: the counters' deadline, d 9:0 (crl_dsp_cnt). a 7: a read: counter d 4:0, 32 bits; a write: all of them back to 0
//   a 10, 11 read: the DSP's mail as 2, 3, but it isn't taken. a 3 written: its interrupt taken back, HALT as it is
// st: levels: they are here before the answer (h_ack) of the request that changed them (bits 0-3; the others a clock of clk later).
module crl_dsp_cdc (
  input  logic        h_clk,
  input  logic        h_rst,
  input  logic        h_v,
  input  logic        h_we,
  input  logic [3:0]  h_a,
  input  logic [31:0] h_d,
  output logic        h_ack,
  output logic [31:0] h_q,
  output logic        h_irq,
  output logic [7:0]  h_st,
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
  input  logic        irq,
  input  logic [7:0]  st,
  output logic        c_rd,    // till c_rdy
  input  logic        c_rdy,
  input  logic [31:0] c_q,
  output logic        c_clr,
  output logic        c_dl
);
  localparam string SYN = "-name SYNCHRONIZER_IDENTIFICATION FORCED";
  // h_clk
  logic        rq, bz, wq;
  logic [3:0]  aq;
  logic [31:0] dq;
  logic [31:0] qq;
  logic        ak;             // clk's
  (* altera_attribute = SYN *) logic [2:0] ha;
  (* altera_attribute = SYN *) logic [1:0] hi;
  (* altera_attribute = SYN *) logic [7:0] s0, s1;
  assign h_irq = hi[1];
  assign h_st  = s1;
  always_ff @(posedge h_clk) begin
    ha    <= {ha[1:0], ak};
    hi    <= {hi[0], irq};
    s0    <= st;
    s1    <= s0;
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
      s0    <= '0;
      s1    <= '0;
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
  assign c_rd  = go && !wq && aq == 4'd7;
  assign c_clr = go && wq && aq == 4'd7;
  assign c_dl  = go && wq && aq == 4'd6;
  assign a     = aq[2:0];
  assign d     = dq;
  always_ff @(posedge clk) begin
    ds <= {ds[1:0], rq};
    if (go && (!iv || iv_rdy) && (!c_rd || c_rdy)) begin
      ak <= ds[2];
      qq <= c_rd ? c_q : {16'h0, q};
    end
    if (rst) begin
      ds <= '0;
      ak <= 1'b0;
    end
  end
endmodule
