// crl_tsp_att_div, timing stand-in (not for use): the products as the inputs' bits, same ports and output
// registers (see syn/crl_tsp_att_smul.sv for the command)
module crl_tsp_att_div (
  input  logic               clk,
  input  logic [20:0]        qa,
  input  logic [12:0]        qb,
  output logic [33:0]        qp,
  input  logic signed [12:0] da,
  input  logic [12:0]        db,
  output logic signed [26:0] dp,
  input  logic signed [26:0] sa,
  input  logic [20:0]        sb,
  output logic signed [47:0] sp,
  input  logic signed [26:0] ta,
  input  logic [20:0]        tb,
  output logic signed [47:0] tp
);
  always_ff @(posedge clk) begin
    qp <= {qa, qb};
    dp <= {1'b0, da, db};
    sp <= {sa, sb};
    tp <= {ta, tb};
  end
endmodule
