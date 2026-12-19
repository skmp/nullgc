// crl_isp_raster_div: a divide by 12 lane of the isp start (docs/fpga/RTL.md 6.1). q is the low 26 bits of n / 12,
// floored (tr 0: mdl_walk_start's floor((e - b) / 12)) or toward 0 (tr 1, b 0: C's p->dx[k] / 12).
// floor((e - 1) / 12) = floor(e / 12) - (e % 12 == 0), so b only picks the constant of the last adder.
// No product: floor(n / 12) = floor(m / 3), m = n >>> 2 = u - 2^29 s (u = n[30:2], s the sign), and -2^29 = 1 - 3 K (K = (2^29 + 1) / 3), so floor(m / 3) = floor((u + s) / 3) - s K: a radix-4 remainder chain over u
// (15 digits, a remainder 0-2 between them) and one adder that adds -K, the + 1 of u + s, the round toward 0 and
// the - b. Every n gives the model's bits but e - b = -2^31 - 1 (the model's s32 wraps there; no setup gives it).
// The radix-4 digits are mapped 2 a lut level (a remainder and 4 bits: 6 inputs).
// Latency 4: n at clock t, q from t + 4 (input register, 2 chain stages, output register); a divide a clock.
(* multstyle = "logic" *)
module crl_isp_raster_div (
  input  logic        clk,
  input  logic [31:0] n,
  input  logic        tr,
  input  logic        b,
  output logic [25:0] q
);
  localparam logic [25:0] NK = 26'(-178956971);

  // a digit: t = 4 r + d -> t / 3 , t % 3
  function automatic logic [3:0] dig(input logic [1:0] r, input logic [1:0] d);
    case ({r, d})
      4'd0: dig = {2'd0, 2'd0};
      4'd1: dig = {2'd0, 2'd1};
      4'd2: dig = {2'd0, 2'd2};
      4'd3: dig = {2'd1, 2'd0};
      4'd4: dig = {2'd1, 2'd1};
      4'd5: dig = {2'd1, 2'd2};
      4'd6: dig = {2'd2, 2'd0};
      4'd7: dig = {2'd2, 2'd1};
      4'd8: dig = {2'd2, 2'd2};
      4'd9: dig = {2'd3, 2'd0};
      4'd10: dig = {2'd3, 2'd1};
      default: dig = {2'd3, 2'd2};
    endcase
  endfunction

  // the input register
  logic [31:0] n0;
  logic        t0, b0;
  always_ff @(posedge clk) begin
    n0 <= n;
    t0 <= tr;
    b0 <= b;
  end

  // digits 14 .. 8 of {0 , u}: the quotient's bits 29 .. 16 (25 .. 16 kept) and the remainder
  logic [29:0] u;
  logic [1:0]  ra;
  logic [13:0] qa;
  always_comb begin
    logic [3:0] x;
    u  = {1'b0, n0[30:2]};
    ra = 2'd0;
    for (int i = 14; i >= 8; i--) begin
      x               = dig(ra, u[2*i+:2]);
      qa[2*(i-8)+:2] = x[3:2];
      ra              = x[1:0];
    end
  end
  logic [9:0]  q1;
  logic [15:0] u1;
  logic [1:0]  r1, l1;
  logic        s1, t1, bb1;
  always_ff @(posedge clk) begin
    q1 <= qa[9:0];
    u1 <= u[15:0];
    r1 <= ra;
    l1 <= n0[1:0];
    s1 <= n0[31];
    t1 <= t0;
    bb1 <= b0;
  end

  // digits 7 .. 0
  logic [1:0]  rb;
  logic [15:0] qb;
  always_comb begin
    logic [3:0] x;
    rb = r1;
    for (int i = 7; i >= 0; i--) begin
      x          = dig(rb, u1[2*i+:2]);
      qb[2*i+:2] = x[3:2];
      rb         = x[1:0];
    end
  end
  logic [25:0] q2;
  logic [1:0]  r2, l2;
  logic        s2, t2, bb2;
  always_ff @(posedge clk) begin
    q2 <= {q1, qb};
    r2 <= rb;
    l2 <= l1;
    s2 <= s1;
    t2 <= t1;
    bb2 <= bb1;
  end

  // n < 0: - K , + 1 when u % 3 == 2 (the s of u + s) , + 1 toward 0 when n % 12 != 0 ; - b when n % 12 == 0
  // (n % 12 = 4 ((u + s) % 3) + n[1:0] , floored)
  logic        z12;
  logic [1:0]  ki;
  logic [25:0] k;
  assign z12 = (s2 ? r2 == 2'd2 : r2 == 2'd0) && l2 == 2'd0;
  assign ki  = 2'd1 + 2'(s2 && r2 == 2'd2) + 2'(s2 && t2 && !z12) - 2'(bb2 && z12);
  always_comb
    case ({s2, ki})
      3'b100: k = NK - 26'd1;
      3'b101: k = NK;
      3'b110: k = NK + 26'd1;
      3'b111: k = NK + 26'd2;
      3'b000: k = '1;
      default: k = '0;
    endcase
  always_ff @(posedge clk) q <= q2 + k;
endmodule
