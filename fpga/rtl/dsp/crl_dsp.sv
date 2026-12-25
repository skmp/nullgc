// crl_dsp: the GameCube's audio DSP (docs/fpga/DSP.md; the behaviour: docs/hw/DSP.md, src/gc/dsp): the core w/ its memories,
// the hardware registers w/ DMA and accelerator, and the CPU side's mailboxes and control register. Five stages: fetch, D
// (decode, flow), A (addresses, memory reads), R (memory data, operands), E (arithmetic, stores), the flags a clock later. An
// instruction a clock when nothing has to wait. The two ROMs are empty: ld_* fills them.
module crl_dsp
  import crl_dsp_pkg::*;
#(
  parameter int          SETS = 16,                 // of the accelerator's cache, 128 bytes each
  parameter logic [31:0] GUEST_TOP = 32'h35800000,  // the end of guest RAM in DDR3 (docs/fpga/COMMANDS.md 3.3)
  parameter logic [31:0] ARAM_BASE = 32'h33000000   // ARAM's 16 MB, in their order
) (
  input  logic        clk,
  input  logic        rst,
  // CPU side registers (crl_dsp_io)
  input  logic        h_we,
  input  logic        h_re,
  input  logic [2:0]  h_a,
  input  logic [15:0] h_d,
  output logic [15:0] h_q,
  output logic        h_irq,
  // the ROMs: ld_c 0 instructions (4K words), 1 coefficients (2K)
  input  logic        ld_we,
  input  logic        ld_c,
  input  logic [11:0] ld_a,
  input  logic [15:0] ld_d,
  // aram lines that the CPU side wrote: iv_n from iv_a, 0 all. held till iv_rdy
  input  logic        iv,
  output logic        iv_rdy,
  input  logic [17:0] iv_a,
  input  logic [7:0]  iv_n,
  // memory: guest RAM and ARAM, an F2SDRAM port of 64 bits (Avalon-MM, bursts of mem_n)
  output logic [31:3] mem_a,
  output logic [7:0]  mem_n,
  output logic        mem_rd,
  output logic        mem_wr,
  output logic [63:0] mem_wd,
  output logic [7:0]  mem_be,
  input  logic        mem_wait,
  input  logic        mem_rv,
  input  logic [63:0] mem_q,
  output logic        mem_last,
  output logic [7:0]  st         // crl_dsp_io's
);
  logic        c_rst, c_run, c_halt;
  logic [15:0] c_boot;
  logic [7:0]  x_set;

  // instruction memory: IRAM's even and odd words, IROM
  logic [15:0] fa, q, qe, qo, qr;
  logic        fre, dm_v, dm_rdy, dm_rdyd, dm_we, dm_i, dm_iq;
  logic [1:0]  fs;
  logic [10:0] dm_a;
  logic [31:0] dm_d, dm_qd, dm_qi;
  crl_dsp_dp #(.D(2048)) u_ie (.clk, .we(dm_v && dm_we && dm_i), .wa(dm_a), .wd(dm_d[31:16]), .wq(dm_qi[31:16]), .re(fre), .ra(fa[11:1]), .rd(qe));
  crl_dsp_dp #(.D(2048)) u_io (.clk, .we(dm_v && dm_we && dm_i), .wa(dm_a), .wd(dm_d[15:0]), .wq(dm_qi[15:0]), .re(fre), .ra(fa[11:1]), .rd(qo));
  crl_dsp_ram #(.W(16), .D(4096)) u_ir (.clk, .we(ld_we && !ld_c), .wa(ld_a), .wd(ld_d), .re(fre), .ra(fa[11:0]), .rd(qr));
  always_ff @(posedge clk) begin
    if (fre) fs <= fa[14:12] != 3'd0 ? 2'd3 : fa[15] ? 2'd2 : {1'b0, fa[0]};
    dm_iq <= dm_i;
  end
  always_comb
    unique case (fs)
      2'd0: q = qe;
      2'd1: q = qo;
      2'd2: q = qr;
      2'd3: q = 16'h0;
    endcase

  // the stages
  logic        d_go /*verilator public_flat_rd*/, a_v /*verilator public_flat_rd*/, a_go /*verilator public_flat_rd*/, a_hold, a_blk, r_v /*verilator public_flat_rd*/, r_go, r_hold, e_v /*verilator public_flat_rd*/, w_v /*verilator public_flat_rd*/;
  uop_t        d_u, d_op, a_u, r_u, e_u;
  logic [15:0] d_imm, d_abs, a_imm, r_a, ra, ea0, ea3, sa, r_sta, e_sta, w, wq, m1, m2, sr, sr_d, p_q;
  logic [7:0]  cr;
  logic        sr_we, ea0_io, ea3_io, g_we;
  logic [15:0] rn;
  logic [1:0]  p_sel;

  logic        il, il_q, il_ok;
  crl_dsp_seq u_seq (.clk, .rst(c_rst), .boot(c_boot), .run(c_run), .fa, .fre, .q, .d_go, .d(d_u), .d_op, .d_imm, .d_abs, .a_v, .a(a_u),
    .a_hold, .a_blk, .r_v, .r(r_u), .r_a, .il, .il_a(r_sta), .e_v, .e(e_u), .w_v, .w, .wq, .cr, .sr, .sr_we, .sr_d, .p_sel, .p_q,
    .x_set, .halt(c_halt));
  crl_dsp_agu u_agu (.clk, .rst(c_rst), .d_en(!a_hold), .d(d_op), .d_abs, .a_go, .a(a_u), .a_imm, .ea0, .ea3, .io0(ea0_io),
    .io3(ea3_io), .ra, .cr, .g_we, .g_dr(r_u.dr), .g_d(rn));
  assign g_we = r_go && r_u.we;

  // hardware registers. a read waits in A till the stores to them before it are done (all, when it is half of a pair). what
  // comes after one that can raise an exception waits in D (ACDRAW, ACDSAMP at the end; ACDRAW's write; late to know: a
  // few others too). behind a
  // write that starts something (YN2, DSBL, ACDRAW) the next access waits
  logic        a_io0, a_io1, a_io3, a_ios, a_ior /*verilator public_flat_rd*/, a_iow, a_raw, a_xr, r_xr, acc_end, w_ioq, r_ior /*verilator public_flat_rd*/, r_ios, r_sp, r_raw, e_ios, e_sp, e_raw, w_io, w_sp, w_raw, io_go, io_ok /*verilator public_flat_rd*/, io_bz;
  logic [7:0]  a_ioa, r_ioa, w_ioa;
  logic        io_q, samp_ok, r_smp, m_busy, dp_v, dp_w, a_dma;
  logic [7:0]  dp_a, dp_e;
  logic [15:0] io_d /*verilator public_flat_rd*/, io_dq, samp;
  assign io_ok = io_q || samp_ok;
  assign io_d  = r_smp ? samp : io_dq;
  assign a_ior  = a_v && (a_io0 || a_io1);
  assign a_iow  = a_v && a_u.st && a_ios;
  assign a_raw  = a_iow && sa[6] && sa[3:0] == 4'h3;
  assign a_xr   = (a_ior && (acc_end || w_ioq)) || (a_v && a_io3);
  assign a_hold = r_hold || ((a_ior || a_iow) && r_v && r_ior) || (a_v && a_dma) || (a_iow && sa[3:0] == 4'hB && m_busy) || (a_ior && ((r_v && r_ios) || e_ios || w_io || io_bz || (a_u.ld1 && ((r_v && r_u.st) || (e_v && e_u.st))))) || (a_iow && ((r_v && r_sp) || e_sp || w_sp || io_bz));
  assign a_blk  = a_xr || a_raw || (r_v && r_xr) || r_raw || e_raw || w_raw;
  assign r_hold = r_v && ((r_ior && !io_ok) || (r_u.ilr && !il_ok));
  assign a_go   = a_v && !a_hold;
  assign r_go   = r_v && !r_hold;
  assign il     = r_v && r_u.ilr && !il_q && !il_ok;

  always_ff @(posedge clk) begin
    // A
    if (!a_hold) begin
      a_v <= d_go;
      if (d_go) begin
        a_u   <= d_u;
        a_imm <= d_imm;
      end
    end
    // R
    if (!r_hold) begin
      r_v <= a_go;
      if (a_go) r_u <= a_u;
      r_a   <= a_u.agr ? ra : a_imm;
      r_ior <= a_ior;
      r_xr  <= a_xr;
      r_ios <= a_iow;
      r_sp  <= a_iow && (sa[7:0] == 8'hDC || sa[7:0] == 8'hCB || sa[7:0] == 8'hD3);
      r_raw <= a_raw && a_go;
      r_smp <= a_ioa == 8'hDD;
    end else if (il_q) r_a <= q;
    il_q  <= il;
    il_ok <= il_q;
    io_go <= a_go && a_ior;
    // E
    e_v   <= r_go;
    if (r_go) e_u <= r_u;
    e_sta <= r_sta;
    e_ios <= r_go && r_ios;
    e_sp  <= r_go && r_sp;
    e_raw <= r_go && r_raw;
    // W
    w_v   <= e_v && (e_u.fw || e_u.lzw);
    w_io  <= e_ios;
    w_ioq <= w_io;
    w_sp  <= e_sp;
    w_raw <= e_raw;
    w_ioa <= e_sta[7:0];
    if (c_rst) begin
      a_v   <= 1'b0;
      r_v   <= 1'b0;
      e_v   <= 1'b0;
      w_v   <= 1'b0;
      r_raw <= 1'b0;
      e_ios <= 1'b0;
      e_sp  <= 1'b0;
      e_raw <= 1'b0;
      w_io  <= 1'b0;
      w_sp  <= 1'b0;
      w_raw <= 1'b0;
      il_q  <= 1'b0;
      il_ok <= 1'b0;
      io_go <= 1'b0;
    end
  end

  crl_dsp_mem u_mem (.clk, .ld0(a_u.ld0), .ld1(a_u.ld1), .lsw(a_u.lsw), .ssw(a_u.ssw), .st(a_u.st), .dp_v, .dp_a, .dp_e, .dp_w, .a_dma, .ea0, .ea3, .ea0_io, .ea3_io, .r_hold, .m1, .m2, .io(io_d),
    .a_io0, .a_io1, .a_ios, .sa, .a_io3, .a_ioa, .r_ioa, .r_sta, .r_st(r_v && r_u.st), .e_st(e_v && e_u.st), .e_sta, .w, .wq,
    .dm_v(dm_v && !dm_i), .dm_rdy(dm_rdyd), .dm_we, .dm_a, .dm_d, .dm_q(dm_qd), .cf_we(ld_we && ld_c), .cf_a(ld_a[10:0]), .cf_d(ld_d));
  assign dm_rdy = dm_i || dm_rdyd;

  crl_dsp_alu u_alu (.clk, .rst(c_rst), .r_go, .r(r_u), .r_a, .m1, .m2, .e_v, .e(e_u), .w, .wq, .rn, .sr_we, .sr_d, .sr, .p_sel, .p_q);

  crl_dsp_io #(.SETS(SETS), .GUEST_TOP(GUEST_TOP), .ARAM_BASE(ARAM_BASE)) u_hw (.clk, .rst, .h_we, .h_re, .h_a, .h_d, .h_q, .h_irq, .c_rst, .c_boot, .c_run, .c_halt, .ie(sr[9]), .x_set,
    .rd_go(io_go), .rd_n(a_ioa), .rd_a(r_ioa), .rd_ok(io_q), .rd_d(io_dq), .samp_ok, .samp, .acc_end, .w_v(w_io), .w_a(w_ioa), .w_d(wq), .busy(io_bz), .m_busy, .dp_v, .dp_a, .dp_e, .dp_w, .dm_v, .dm_rdy, .dm_we,
    .dm_i, .dm_a, .dm_d, .dm_q(dm_iq ? dm_qi : dm_qd), .iv, .iv_rdy, .iv_a, .iv_n, .mem_a, .mem_n, .mem_rd, .mem_wr,
    .mem_wd, .mem_be, .mem_wait, .mem_rv, .mem_q, .mem_last, .st);
endmodule
