// crl_dsp_sh: the 40 bit shifter: left by n, or right by -n w/ zeros or the sign (n 7 bits, signed). Two DSP blocks: v
// times 2^k's low part, k = n, or 40 + n and the upper half of 80 bits; the rest of k picks 40 bits of the product. n and vs
// are taken in R (en), v0, v1 and q are E's.
module crl_dsp_sh (
  input  logic        clk,
  input  logic        en,
  input  logic [6:0]  n,
  input  logic        vs,      // R's too: shifts v1, not v0
  input  logic [39:0] v0,
  input  logic [39:0] v1,
  input  logic        ar,
  output logic [39:0] q
);
  logic [5:0]  k;
  logic        big;
  logic        r;
  logic [1:0]  c;
  logic [15:0] m;
  logic [39:0] v;
  (* dont_merge *) logic vq;   // next to the multipliers
  assign v = vq ? v1 : v0;
  assign k   = {n[5:3] + (n[6] ? 3'd5 : 3'd0), n[2:0]};
  assign big = k[5] && (k[4] || (k[3] && k[2:0] != 3'd0));
  always_ff @(posedge clk)
    if (en) begin
      r <= n[6];
      vq <= vs;
      c <= big ? 2'd0 : k[5:4];
      m <= big ? {15'h0, n[6]} : 16'h1 << k[3:0];
    end

  logic               s;
  logic [39:0]        lo;
  logic signed [33:0] hi;
  logic [79:0]        p;
  assign s  = r && ar && v[39];
  assign lo = v[23:0] * m;
  assign hi = $signed({s, v[39:24]}) * $signed({1'b0, m});
  assign p  = {{23{hi[32]}}, hi[32:16], lo[39:24] | hi[15:0], lo[23:0]};
  always_comb
    unique case ({r, c})
      3'b000, 3'b011: q = p[39:0];
      3'b001:         q = {p[23:0], 16'h0};
      3'b010:         q = {p[7:0], 32'h0};
      3'b100, 3'b111: q = p[79:40];
      3'b101:         q = p[63:24];
      3'b110:         q = p[47:8];
    endcase
endmodule
