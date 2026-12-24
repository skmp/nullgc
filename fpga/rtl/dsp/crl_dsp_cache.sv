// crl_dsp_cache: the accelerator's cache of ARAM (docs/fpga/DSP.md 4): SETS sets of 2 lines of 64 bytes (16 sets: 2 M10K of
// data, 2 of tags). The 8 bytes at a are in q once ok, 2 clocks after they are asked for, and stay till others are. After
// each lookup the line after a's is looked up too and read when it isn't there. One line is read at a time, lookups go on
// meanwhile; it takes the place of either in its set, in turns. iv: lines that others wrote go out (iv_n of them from iv_a,
// 0: all), wi: the one at a that the accelerator writes; both are taken (rdy) between two lines' reads.
module crl_dsp_cache #(
  parameter  int SETS = 16,
  parameter int L = $clog2(SETS),
  parameter int T = 18 - L
) (
  input  logic        clk,
  input  logic        rst,
  input  logic        need,
  input  logic [23:3] a,
  output logic        ok,
  output logic [63:0] q,
  input  logic        wi,
  output logic        wi_rdy,
  input  logic        iv,
  output logic        iv_rdy,
  input  logic [17:0] iv_a,
  input  logic [7:0]  iv_n,
  // a line, 8 beats
  output logic        rd,      // held till rd_rdy
  input  logic        rd_rdy,
  output logic [17:0] rd_a,
  input  logic        rv,
  input  logic [63:0] rq,
  output logic        idle
);
  // F_CLR: f's set goes out. F_CHK: f was looked up. F_OUT: f's set, the way it goes to. F_IV, F_IVC: f goes out
  typedef enum logic [2:0] { F_CLR, F_IDLE, F_CHK, F_OUT, F_REQ, F_GET, F_IV, F_IVC } st_t;
  st_t          s /*verilator public_flat_rw*/;
  logic         qv /*verilator public_flat_rw*/, lk, pc, pd, way, nw, tv, hit, miss, one, last;
  logic [1:0]   tw, h;
  logic [23:3]  qa;
  logic [17:0]  f, la, ln;
  logic [7:0]   n;
  logic [2:0]   bt;
  assign la   = a[23:6];
  assign ln   = f + 1'b1;
  assign ok   = qv && qa == a;
  assign rd   = s == F_REQ;
  assign rd_a = f;
  assign last = s == F_GET && rv && bt == 3'd7;
  assign idle = s == F_IDLE;

  // the tags: read for a lookup when there is one, else for f
  logic [L-1:0] ra;
  logic [T-1:0] cmp;
  logic         go;
  assign go  = need && !ok && !lk && tw == 2'b00 && s != F_CLR && s != F_IV && s != F_IVC && !(s == F_IDLE && (wi || iv));
  assign ra  = go ? la[L-1:0] : f[L-1:0];
  assign cmp = lk ? la[17:L] : f[17:L];
  assign tv  = s == F_GET;
  genvar gv_i;
  generate
  for (gv_i = 0; gv_i < 2; gv_i++) begin : g_w
    logic [T:0] t;
    crl_dsp_ram #(.W(T + 1), .D(SETS)) u_t (.clk, .we(tw[gv_i]), .wa(f[L-1:0]), .wd({tv, f[17:L]}), .re(1'b1), .ra, .rd(t));
    assign h[gv_i]  = t == {1'b1, cmp};
    assign tw[gv_i] = s == F_CLR || (s == F_IVC && h[gv_i]) || ((s == F_OUT || last) && way == 1'(gv_i));
  end
  endgenerate
  assign hit  = lk && h != 2'b00;
  assign miss = lk && h == 2'b00;
  crl_dsp_ram #(.W(64), .D(SETS * 16)) u_d (.clk, .we(s == F_GET && rv), .wa({f[L-1:0], way, bt}), .wd(rq), .re(hit),
    .ra({la[L-1:0], h[1], a[5:3]}), .rd(q));

  assign wi_rdy = s == F_IDLE && !lk;
  assign iv_rdy = s == F_IDLE && !lk && !wi;
  always_ff @(posedge clk) begin
    lk <= go;
    pc <= 1'b0;
    if (hit) begin
      qa <= a;
      qv <= 1'b1;
    end
    unique case (s)
      F_CLR: begin
        f <= ln;
        if (&f[L-1:0]) s <= F_IDLE;
      end
      F_IDLE: begin
        bt  <= '0;
        one <= wi;
        n   <= iv_n;
        if (lk) begin
          f <= la;
          if (miss) s <= F_OUT;
          else pd <= 1'b1;         // f's next has to be looked at
        end else if (wi || iv) begin
          f  <= wi ? la : iv_n == '0 ? '0 : iv_a;
          s  <= !wi && iv_n == '0 ? F_CLR : F_IV;
          qv <= 1'b0;
          pd <= 1'b0;
        end else if (pd) begin
          f  <= ln;
          pd <= 1'b0;
          pc <= 1'b1;
        end else if (pc && !go) s <= F_CHK;
      end
      F_CHK: s <= h == 2'b00 ? F_OUT : F_IDLE;
      F_OUT: begin
        nw <= !way;
        s  <= F_REQ;
      end
      F_REQ: if (rd_rdy) s <= F_GET;
      F_GET: if (rv) begin
        bt <= bt + 1'b1;
        if (last) begin
          way <= nw;
          s   <= F_IDLE;
        end
      end
      F_IV: s <= F_IVC;
      F_IVC: begin
        f <= ln;
        n <= n - 1'b1;
        s <= one || n == 8'd1 ? F_IDLE : F_IV;
      end
      default: s <= F_CLR;
    endcase
    if (rst) begin
      s   <= F_CLR;
      f   <= '0;
      qv  <= 1'b0;
      lk  <= 1'b0;
      pd  <= 1'b0;
      way <= 1'b0;
    end
  end
endmodule
