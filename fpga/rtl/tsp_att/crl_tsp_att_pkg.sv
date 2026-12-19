// crl_tsp_att_pkg: the clamps of tsp_att (setup.h gx_z_clamp, gx_c_clamp) and the texcoord divide's reciprocal table
// (gx_rcp_px_tab, setup.cpp: base 13 bits, its top bit always 1, and the slope as mdl_rcp21 takes it: the difference
// to the next base, 4096 after the last; entry 13 is 127 where the table says 128).
package crl_tsp_att_pkg;
  // gx_z_clamp: v is bits [45:15] of a 46-bit plane value, signed
  function automatic logic [23:0] zclamp(input logic [30:0] v);
    if (v[30]) return 24'd0;
    if (|v[29:24]) return 24'hFFFFFF;
    return v[23:0];
  endfunction

  // gx_c_clamp: v is bits [29:15] of a 30-bit plane value, signed
  function automatic logic [7:0] cclamp(input logic [14:0] v);
    if (v[14]) return 8'd0;
    if (|v[13:8]) return 8'hFF;
    return v[7:0];
  endfunction

  // mdl_rcp21's table: {slope 8, base 12 (bit 12 is 1)}, entry i at bits i * 20, 31 first (a constant: each bit
  // maps to a lut of the 5 index bits)
  localparam logic [639:0] RCP_TAB = {
    {8'd64, 12'd64}, {8'd68, 12'd132}, {8'd68, 12'd200}, {8'd72, 12'd272},
    {8'd74, 12'd346}, {8'd77, 12'd423}, {8'd80, 12'd503}, {8'd81, 12'd584},
    {8'd85, 12'd669}, {8'd88, 12'd757}, {8'd92, 12'd849}, {8'd95, 12'd944},
    {8'd100, 12'd1044}, {8'd101, 12'd1145}, {8'd107, 12'd1252}, {8'd112, 12'd1364},
    {8'd116, 12'd1480}, {8'd121, 12'd1601}, {8'd127, 12'd1728}, {8'd132, 12'd1860},
    {8'd140, 12'd2000}, {8'd144, 12'd2144}, {8'd152, 12'd2296}, {8'd160, 12'd2456},
    {8'd168, 12'd2624}, {8'd177, 12'd2801}, {8'd187, 12'd2988}, {8'd196, 12'd3184},
    {8'd208, 12'd3392}, {8'd221, 12'd3613}, {8'd233, 12'd3846}, {8'd248, 12'd4094}
  };

  // a + b + c mod 2^44 as one carry chain: a 3:2 compressor (a lut a bit) first (yosys makes a 3 input add a lut
  // ripple: 15 levels for 44 bits)
  function automatic logic [43:0] add3(input logic [43:0] a, input logic [43:0] b, input logic [43:0] c);
    logic [43:0] x, y;
    x = a ^ b ^ c;
    y = (a & b) | (a & c) | (b & c);
    return x + {y[42:0], 1'b0};
  endfunction

  function automatic logic [19:0] rcp_tab(input logic [4:0] i);
    return RCP_TAB[32'(i) * 20 +: 20];
  endfunction
endpackage
