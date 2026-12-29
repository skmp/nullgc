// crl_dsp_sh: the 40 bit shifter: left by n, or right by -n w/ zeros or the sign (n 7 bits, signed). Two DSP blocks: v
// times 2^k's low part, k = n, or 40 + n and the upper half of 80 bits; the rest of k picks 40 bits of the product. n, ar
// and vn (what v is in E) are R's, q is E's. Everything the multipliers get comes from registers without an enable: a
// shift into an accumulator that is shifted again in the next clock is the longest loop here.
module crl_dsp_sh (
  input  logic        clk,
  input  logic [6:0]  n,
  input  logic        ar,
  input  logic [39:0] vn,
  output logic [39:0] q
);
  logic [5:0]  k;
  logic        big;
  logic        r;
  logic [1:0]  c;
  logic [15:0] m;
  logic [39:0] v;
  logic        s;
  assign k   = {n[5:3] + (n[6] ? 3'd5 : 3'd0), n[2:0]};
  assign big = k[5] && (k[4] || (k[3] && k[2:0] != 3'd0));
  always_ff @(posedge clk) begin
    v <= vn;
    s <= n[6] && ar && vn[39];
    r <= n[6];
    c <= big ? 2'd0 : k[5:4];
    m <= big ? {15'h0, n[6]} : 16'h1 << k[3:0];
  end

  logic [39:0]        lo;
  logic signed [33:0] hi;
  logic [79:0]        p;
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
