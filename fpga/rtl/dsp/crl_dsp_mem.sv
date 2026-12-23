// crl_dsp_mem: data memory: DRAM, 4 banks of 1K words (the hardware's), each 512 x 32 so that a DMA moves 32 bits a clock,
// and the coefficient ROM, 2 banks of 1K. Two loads in the same 1K are one, at the first's address (docs/hw/DSP.md). A
// reads: the data is there in R. The store writes in E; loads that read in the clocks before that are forwarded: from w
// (the store is in E while the load is in R) or from wq (it was a clock before). DMA goes through the stores' port when
// there is no store in its bank; what it hasn't moved yet can't be touched (programs run behind a DMA, at the original's
// speed: 32 bits a clock).
module crl_dsp_mem (
  input  logic        clk,
  input  logic        ld0,
  input  logic        ld1,
  input  logic        lsw,
  input  logic        ssw,
  input  logic        st,
  input  logic [15:0] ea0,
  input  logic [15:0] ea3,
  input  logic        ea0_io,  // they are of a hardware register
  input  logic        ea3_io,
  input  logic        r_hold,
  output logic [15:0] m1,      // in R
  output logic [15:0] m2,
  input  logic [15:0] io,      // a hardware register's value, for a load that asks for one
  output logic        a_io0,   // in A: load 1, load 2, the store are of a hardware register
  output logic        a_io1,
  output logic        a_ios,
  output logic [15:0] sa,      // in A: the store's address
  output logic [7:0]  a_ioa,   // in A and R: the register to read
  output logic [7:0]  r_ioa,
  // stores: r_st, e_st valid in R and E
  output logic [15:0] r_sta,
  input  logic        r_st,
  input  logic        e_st,
  input  logic [15:0] e_sta,
  input  logic [15:0] w,
  input  logic [15:0] wq,
  // a dma that isn't over: 32 bytes of DRAM each, from dp_a on, dp_n + 1 of them, its own still to come. a_dma: A's
  // instruction touches one
  input  logic        dp_v,
  input  logic [7:0]  dp_a,
  input  logic [7:0]  dp_n,
  output logic        a_dma,
  // dma: a word pair, dm_q a clock after a read
  input  logic        dm_v,
  output logic        dm_rdy,
  input  logic        dm_we,
  input  logic [10:0] dm_a,
  input  logic [31:0] dm_d,
  output logic [31:0] dm_q,
  // the coefficient ROM's load port
  input  logic        cf_we,
  input  logic [10:0] cf_a,
  input  logic [15:0] cf_d
);
  logic [15:0] l0;
  assign l0 = lsw ? ea3 : ea0;
  assign sa = ssw ? ea3 : ea0;

  assign a_io0 = ld0 && (lsw ? ea3_io : ea0_io);
  assign a_io1 = ld1 && ea3_io;
  assign a_ios = ssw ? ea3_io : ea0_io;

  assign a_ioa = a_io0 ? l0[7:0] : ea3[7:0];

  logic       u0, u3;
  logic [7:0] o0, o3;
  assign o0    = ea0[11:4] - dp_a;
  assign o3    = ea3[11:4] - dp_a;
  assign u0    = (ld0 && !lsw) || (st && !ssw);
  assign u3    = ld1 || (ld0 && lsw) || (st && ssw);
  assign a_dma = dp_v && ((u0 && ea0[15:12] == 4'd0 && o0 <= dp_n) || (u3 && ea3[15:12] == 4'd0 && o3 <= dp_n));

  // stores
  logic e_dram /*verilator public_flat_rd*/;
  assign e_dram = e_st && e_sta[15:12] == 4'd0;
  assign dm_rdy = !(e_dram && e_sta[11:10] == dm_a[10:9]);

  logic [31:0] bq [4];
  logic [31:0] dq [4];
  logic [1:0]  dmb;
  for (genvar b = 0; b < 4; b++) begin : g_b
    logic        hit, dwe;
    logic [8:0]  ra, wa;
    assign ra  = ld0 && l0[15:12] == 4'd0 && l0[11:10] == 2'(b) ? l0[9:1] : ea3[9:1];
    assign hit = e_dram && e_sta[11:10] == 2'(b);
    assign dwe = dm_v && dm_we && dm_a[10:9] == 2'(b);
    assign wa  = hit ? e_sta[9:1] : dm_a[8:0];
    crl_dsp_dp #(.D(512)) u_h (.clk, .we(hit ? !e_sta[0] : dwe), .wa, .wd(hit ? w : dm_d[31:16]), .wq(dq[b][31:16]),
      .re(!r_hold), .ra, .rd(bq[b][31:16]));
    crl_dsp_dp #(.D(512)) u_l (.clk, .we(hit ? e_sta[0] : dwe), .wa, .wd(hit ? w : dm_d[15:0]), .wq(dq[b][15:0]),
      .re(!r_hold), .ra, .rd(bq[b][15:0]));
  end
  always_ff @(posedge clk) dmb <= dm_a[10:9];
  assign dm_q = dq[dmb];

  logic [15:0] cq [2];
  for (genvar b = 0; b < 2; b++) begin : g_c
    crl_dsp_ram #(.W(16), .D(1024)) u_c (.clk, .we(cf_we && cf_a[10] == 1'(b)), .wa(cf_a[9:0]), .wd(cf_d), .re(!r_hold),
      .ra(ld0 && l0[15:11] == 5'h02 && l0[10] == 1'(b) ? l0[9:0] : ea3[9:0]), .rd(cq[b]));
  end

  // R: where each load's word is
  logic [2:0]  b0, b1;     // {half, bank}
  logic        c0, c1, d0, d1, e0, e1, f0, f1, one, io1, io2;
  logic [15:0] v0, v1;
  always_ff @(posedge clk)
    if (!r_hold) begin
      b0    <= {l0[0], l0[11:10]};
      b1    <= {ea3[0], ea3[11:10]};
      d0    <= l0[15:12] == 4'd0;
      d1    <= ea3[15:12] == 4'd0;
      c0    <= l0[15:11] == 5'h02;
      c1    <= ea3[15:11] == 5'h02;
      io1   <= a_io0;
      io2   <= a_io1;
      r_ioa <= a_ioa;
      one   <= ea0[15:10] == ea3[15:10];
      // the store in R now is in E then, the one in E now in wq
      e0    <= r_st && l0 == r_sta;
      f0    <= e_st && l0 == e_sta;
      e1    <= r_st && ea3 == r_sta;
      f1    <= e_st && ea3 == e_sta;
      r_sta <= sa;
    end
  assign v0 = d0 ? (b0[2] ? bq[b0[1:0]][15:0] : bq[b0[1:0]][31:16]) : c0 ? cq[b0[0]] : io1 ? io : 16'h0;
  assign v1 = d1 ? (b1[2] ? bq[b1[1:0]][15:0] : bq[b1[1:0]][31:16]) : c1 ? cq[b1[0]] : io2 ? io : 16'h0;
  assign m1 = d0 && e0 ? w : d0 && f0 ? wq : v0;
  assign m2 = one ? m1 : d1 && e1 ? w : d1 && f1 ? wq : v1;
endmodule
