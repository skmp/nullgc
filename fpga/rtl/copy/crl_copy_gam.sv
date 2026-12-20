// crl_copy_gam: the copy's gamma ROM (docs/fpga/RTL.md 6.11), round (255 (i / 255) ^ (1 / g)) for g 1.7 (entries
// 0-255) and 2.2 (256-511), the tables of mdl_copy.cpp / sw_copy.cpp. One M10K, registered read (crl_sdp's shape).
module crl_copy_gam (
  input  logic       clk,
  input  logic       re,
  input  logic [8:0] ra,
  output logic [7:0] rd
);
  localparam logic [2047:0] G17 = {
    384'hfffefefdfdfcfbfbfafaf9f8f8f7f7f6f5f5f4f4f3f2f2f1f1f0efefeeeeedececebeaeae9e9e8e7e7e6e5e5e4e3e3e2,
    384'he2e1e0e0dfdededddcdcdbdadad9d8d8d7d6d6d5d4d4d3d2d2d1d0d0cfcececdcccccbcacac9c8c7c7c6c5c5c4c3c3c2,
    384'hc1c0c0bfbebebdbcbbbbbab9b8b8b7b6b5b5b4b3b2b2b1b0afafaeadacacabaaa9a8a8a7a6a5a4a4a3a2a1a0a09f9e9d,
    384'h9c9c9b9a9998979696959493929190908f8e8d8c8b8a89888787868584838281807f7e7d7c7b7a797877767574737271,
    384'h706f6e6d6c6b6a69676665646362615f5e5d5c5b59585756545352514f4e4d4b4a484746444341403e3c3b3937363432,
    128'h302e2c2a282624211f1c1916130f0a00
  };
  localparam logic [2047:0] G22 = {
    384'hfffffefefdfdfcfcfbfbfafaf9f9f9f8f8f7f7f6f6f5f5f4f4f3f3f2f2f1f1f0f0efefeeeeededececebebeaeae9e9e8,
    384'he8e7e7e6e6e5e5e4e4e3e3e2e2e1e1e0e0dfdfdedddddcdcdbdbdadad9d9d8d7d7d6d6d5d5d4d4d3d2d2d1d1d0cfcfce,
    384'hcecdcdcccbcbcacac9c8c8c7c7c6c5c5c4c3c3c2c2c1c0c0bfbebebdbcbcbbbabab9b8b8b7b6b6b5b4b4b3b2b2b1b0af,
    384'hafaeadadacabaaaaa9a8a7a7a6a5a4a4a3a2a1a0a09f9e9d9c9c9b9a9998979796959493929190908f8e8d8c8b8a8988,
    384'h87868584838281807f7e7d7c7b7a78777675747372706f6e6d6b6a696766656362605f5d5c5a5957555452504e4c4a48,
    128'h464442403d3b3835322e2b27221c1500
  };
  (* ramstyle = "M10K" *) logic [7:0] mem [512];

  initial
    for (int i = 0; i < 256; i++) begin
      mem[i]       = G17[8 * i +: 8];
      mem[256 + i] = G22[8 * i +: 8];
    end

  always_ff @(posedge clk)
    if (re) rd <= mem[ra];
endmodule
