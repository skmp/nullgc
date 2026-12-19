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
  input  logic [45:0]        sa,
  input  logic [45:0]        ta,
  input  logic [20:0]        rb,
  output logic [46:0]        slo,
  output logic signed [40:0] shi,
  output logic [46:0]        tlo,
  output logic signed [40:0] thi
);
  always_ff @(posedge clk) begin
    qp  <= {qa, qb};
    dp  <= {1'b0, da, db};
    slo <= {sa[25:0], rb};
    shi <= {sa[45:26], rb};
    tlo <= {ta[25:0], rb};
    thi <= {ta[45:26], rb};
  end
endmodule
