// crl_isp_hsr_zl: one lane of the ISP depth test, the switch of mdl_isp_prim (fpga/model/mdl_isp.cpp): ZFUNC 0
// never, 1 <, 2 ==, 3 <=, 4 >, 5 !=, 6 >=, 7 always, of the (z16 masked) z against the tile buffer's. Combinational.
// after polly2-rtl polly2-core/rtl/isp/isp_depth_cmp_lp.sv (a lane of depth compare)
module crl_isp_hsr_zl (
  input  logic [2:0]  f,
  input  logic [23:0] z,
  input  logic [23:0] b,
  output logic        pass
);
  logic lt, eq;
  assign lt = z < b;
  assign eq = z == b;
  always_comb
    case (f)
      3'd0:    pass = 1'b0;
      3'd1:    pass = lt;
      3'd2:    pass = eq;
      3'd3:    pass = lt || eq;
      3'd4:    pass = !lt && !eq;
      3'd5:    pass = !eq;
      3'd6:    pass = !lt;
      default: pass = 1'b1;
    endcase
endmodule
