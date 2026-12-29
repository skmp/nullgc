// crl_dsp_step: one step of an address register in a circular buffer (docs/hw/DSP.md, dsp_exec.cpp ar_step). A buffer is
// the last wr + 1 words of a block of m + 1, m = wr | 1 w/ ones below its top bit. Both results are added at once, the
// carries out of the block's top bit pick one: up, around when the step leaves the block; down, unless it stays in it.
// D (combinational, the caller registers p_*): the step s and s -+ (wr + 1), where the carries are looked at. A: ar's next.
module crl_dsp_step (
  input  logic [15:0] ix,     // the step, its two's complement w/ ci
  input  logic [15:0] wr,
  output logic [15:0] p_s,
  output logic [15:0] p_t,
  output logic [15:0] p_hot,  // the block's top bit
  output logic [15:0] p_c,    // s -+ (wr + 1)'s carries out of each bit
  input  logic [15:0] s,
  input  logic        c,
  input  logic [15:0] t,
  input  logic [15:0] hot,
  input  logic [15:0] tc,
  input  logic [15:0] ar,
  output logic [15:0] nx,
  output logic        nf      // nx is 0xFFxx: a hardware register's
);
  logic        dn;
  logic [16:0] pt;
  logic [15:0] w;
  assign dn    = ix[15];
  assign w     = dn ? wr : ~wr;
  assign pt    = {1'b0, ix} + {1'b0, w} + 17'(dn);
  assign p_s   = ix;
  assign p_t   = pt[15:0];
  always_comb begin
    p_hot = '0;
    for (int i = 0; i < 16; i++) if (wr[i] || i == 0) p_hot = 16'(1) << i;
  end
  assign p_c = {pt[16], pt[15:1] ^ ix[15:1] ^ w[15:1]};

  logic [16:0] a, b;
  logic        ca, cb;
  assign a  = {1'b0, ar} + {1'b0, s} + 17'(c);
  assign b  = {1'b0, ar} + {1'b0, t} + 17'(c);
  assign ca = |({a[16], a[15:1] ^ ar[15:1] ^ s[15:1]} & hot);
  assign cb = |({b[16], b[15:1] ^ ar[15:1] ^ t[15:1]} & hot);
  // up is late: both sums are looked at before it picks one
  logic        up;
  assign up = s[15] ? !(ca && cb && (tc & hot) != 0) : ca;
  assign nx = up ? b[15:0] : a[15:0];
  assign nf = up ? b[15:8] == 8'hFF : a[15:8] == 8'hFF;
endmodule
