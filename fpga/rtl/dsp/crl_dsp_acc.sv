// crl_dsp_acc: the accelerator (docs/hw/DSP.md, dsp_lle.cpp dsp_acc_sample): samples out of ARAM as they are (ACDRAW, a word
// can be written too) or decoded (ACDSAMP: ADPCM, PCM w/ a gain), one ahead: val is there when its read comes, the next is 3
// clocks after that. The coefficients, GAIN, ACIN and ACSA are in the registers' RAM (s_*); the first three are kept here
// till a register is written or a frame's header takes others (cv). ARAM comes in 32 byte lines, 2 of them: the one in use
// and the one after it. busy: the registers may still be read, no access till it is over.
module crl_dsp_acc (
  input  logic        clk,
  input  logic        rst,
  // register writes (all of them go to s's RAM too)
  input  logic        w_v,
  input  logic [7:0]  w_a,
  input  logic [15:0] w_d,
  // reads: go for a clock, ok w/ the value (samp: in that clock, when there is one)
  input  logic        g_samp,
  input  logic        g_raw,
  output logic        samp_ok,
  output logic [15:0] samp,
  output logic        raw_ok,
  output logic [15:0] raw,
  output logic        busy,
  output logic [5:3]  x,       // an exception, if it is enabled
  output logic [27:0] acca,    // bit 27: write
  output logic [15:0] yn1,
  output logic [15:0] yn2,
  output logic [6:0]  ps,
  output logic        s_re,
  output logic [7:0]  s_a,
  input  logic [15:0] s_q,
  // aram: a line of 8 words of 32 bits, bits 31:16 first, or a 16 bit write. ar_a in 16 bit words
  input  logic        inv,
  output logic        ar_v,
  input  logic        ar_rdy,
  output logic        ar_we,
  output logic [22:0] ar_a,
  output logic [15:0] ar_d,
  input  logic        ar_rv,
  input  logic [31:0] ar_q,
  output logic        ar_idle
);
  typedef enum logic [4:0] { S_IDLE, S_SAMP, S_RAW, S_WR, S_NEXT, S_WAIT, S_SA0, S_SA1, S_SA2, S_HEAD, S_C0, S_C1, S_C2, S_C3, S_C4, S_F, S_P, S_V } st_t;
  st_t         s /*verilator public_flat_rw*/;
  logic [5:0]  fmt /*verilator public_flat_rw*/;
  logic [27:0] ca /*verilator public_flat_rw*/;
  logic [26:0] ea /*verilator public_flat_rw*/;
  logic [15:0] y1 /*verilator public_flat_rw*/, y2 /*verilator public_flat_rw*/, val /*verilator public_flat_rw*/, wd;
  logic [6:0]  psq /*verilator public_flat_rw*/;
  logic        rdy /*verilator public_flat_rw*/, stop /*verilator public_flat_rw*/, dem, end_q, cv /*verilator public_flat_rw*/;
  logic [1:0]  hn;       // steps left: 3 a sample's, 2 and 1 past the header, 0 a raw access
  logic [1:0]  src;
  assign src  = fmt[3:2];
  assign acca = ca;
  assign yn1  = y1;
  assign yn2  = y2;
  assign ps   = psq;

  // the 16 bits at ca
  logic [27:0] ba;
  logic [18:0] cl, nl, fl;
  logic        v0, v1, need, got, oor, hit;
  assign ba  = s == S_HEAD ? {2'b00, ca[26:1]} : fmt[1] ? {ca[26:0], 1'b0} : fmt[0] ? {1'b0, ca[26:0]} : {2'b00, ca[26:1]};
  assign oor = ba[27:24] != 0;
  assign hit = v0 && cl == ba[23:5];
  assign got = oor || hit;
  logic [31:0] bw;
  logic [15:0] bh, smp;
  logic [7:0]  bb;
  logic        f_we;
  logic [2:0]  fc;
  crl_mlab #(.W(32), .D(16)) u_buf (.clk, .we(f_we), .wa({fl[0], fc}), .wd(ar_q), .ra(ba[5:2]), .rd(bw));
  assign bh  = oor ? 16'h0 : ba[1] ? bw[15:0] : bw[31:16];
  assign bb  = ba[0] ? bh[7:0] : bh[15:8];
  assign smp = fmt[1] ? bh : fmt[0] ? {8'h0, bb} : {12'h0, ca[0] ? bb[3:0] : bb[7:4]};
  assign need = s == S_RAW || s == S_HEAD || (s == S_F && !src[0]);

  // lines
  typedef enum logic [1:0] { F_IDLE, F_REQ, F_GET } fs_t;
  fs_t  fs;
  logic kill, zap, wreq;
  assign zap     = inv || (w_v && w_a[7:1] == 7'h6C) || wreq;
  assign f_we    = fs == F_GET && ar_rv;
  assign ar_we   = wreq;
  assign ar_v    = wreq || fs == F_REQ;
  assign ar_a    = wreq ? ca[22:0] : {fl, 4'h0};
  assign ar_d    = wd;
  assign wreq    = s == S_WR && fs == F_IDLE;
  assign ar_idle = fs == F_IDLE && s != S_WR;
  always_ff @(posedge clk) begin
    unique case (fs)
      F_IDLE: if (!wreq && !zap) begin
        if (need && !got) begin
          if (v1 && nl == ba[23:5]) begin
            cl <= nl;
            nl <= nl + 1'b1;
            v0 <= 1'b1;
            v1 <= 1'b0;
          end else begin
            cl <= ba[23:5];
            nl <= ba[23:5] + 1'b1;
            fl <= ba[23:5];
            v0 <= 1'b0;
            v1 <= 1'b0;
            fs <= F_REQ;
          end
        end else if (v0 && !v1) begin
          fl <= nl;
          fs <= F_REQ;
        end
      end
      F_REQ: if (ar_rdy) begin
        fs <= F_GET;
        fc <= '0;
      end
      default: if (ar_rv) begin
        fc <= fc + 1'b1;
        if (fc == 3'd7) begin
          fs <= F_IDLE;
          if (!kill) begin
            if (fl == cl) v0 <= 1'b1;
            else v1 <= 1'b1;
          end
          kill <= 1'b0;
        end
      end
    endcase
    if (zap) begin
      v0 <= 1'b0;
      v1 <= 1'b0;
      if (fs != F_IDLE && !(ar_rv && fc == 3'd7 && fs == F_GET)) kill <= 1'b1;
    end
    if (rst) begin
      fs   <= F_IDLE;
      v0   <= 1'b0;
      v1   <= 1'b0;
      kill <= 1'b0;
    end
  end

  // val = (sample * gain + c1 * yn1 + c2 * yn2) >> 11 , 0 , 16 , 32: a DSP block for two of them and one for the other
  logic signed [15:0] c1, c2, m1, m2;
  logic signed [17:0] gs, gn;
  logic signed [35:0] p, g, sum;
  logic [15:0]        y;
  always_ff @(posedge clk) begin
    m1 <= y1;
    m2 <= y2;
    p  <= c1 * m1 + c2 * m2;
    g  <= gs * gn;
  end
  assign sum = p + {g[35:11], g[10] || src == 2'd0, g[9:0]};
  always_comb begin
    unique case (fmt[5:4])
      2'd0: y = sum[35:26] == {10{sum[35]}} ? sum[26:11] : {sum[35], {15{!sum[35]}}};
      2'd1: y = sum[15:0];
      2'd2: y = sum[35:31] == {5{sum[35]}} ? sum[31:16] : {sum[35], {15{!sum[35]}}};
      2'd3: y = {16{sum[35]}};
    endcase
  end

  // registers read: a clock ahead of their use
  always_comb begin
    s_re = 1'b1;
    unique case (s)
      S_SA0: s_a = 8'hD4;
      S_SA1: s_a = 8'hD5;
      S_C0: s_a = {4'hA, psq[6:4], 1'b0};
      S_C1: s_a = {4'hA, psq[6:4], 1'b1};
      S_C2: s_a = 8'hDE;
      default: begin s_a = 8'hDF; s_re = s == S_C3; end
    endcase
  end

  // a read of ACDSAMP that comes a clock after S_V finds val
  assign busy = s != S_IDLE && !(s == S_V && !dem);
  logic t_end, take;
  assign t_end   = ca[26:0] == ea;
  assign samp_ok = (s == S_SAMP || (s == S_IDLE && g_samp)) && (rdy || stop);
  assign samp    = val;
  assign take    = samp_ok && !stop;
  assign raw_ok  = (s == S_RAW || (s == S_IDLE && g_raw)) && got;
  assign raw     = smp;
  assign x[3]    = raw_ok && end_q;
  assign x[4]    = w_v && w_a == 8'hD3 && ca[27] && t_end;
  assign x[5]    = take && !src[0] && end_q;
  always_ff @(posedge clk) begin
    end_q <= t_end;
    unique case (s)
      S_IDLE: begin
        dem <= 1'b0;
        if (g_samp && !samp_ok) begin
          dem <= 1'b1;
          s   <= cv ? S_F : S_C0;
        end
        if (g_raw) s <= got ? S_NEXT : S_RAW;
        hn <= 2'd0;
        if (w_v)
          case (w_a)
            8'hD1: fmt <= w_d[5:0];
            8'hD3: if (ca[27]) begin
              wd <= w_d;
              s  <= ca[26:23] == 0 ? S_WR : S_NEXT;
            end
            8'hD6: ea[26:16] <= w_d[10:0];
            8'hD7: ea[15:0] <= w_d;
            8'hD8: ca[27:16] <= {w_d[15], w_d[10:0]};
            8'hD9: ca[15:0] <= w_d;
            8'hDA: psq <= w_d[6:0];
            8'hDB: begin
              y1 <= w_d;
              if (stop) val <= w_d;  // past the end it is what is read
            end
            8'hDC: begin
              y2   <= w_d;
              stop <= 1'b0;
              rdy  <= 1'b0;
              if (src != 2'd1) s <= S_C0;
            end
            default: ;
          endcase
      end
      S_SAMP: s <= S_IDLE;
      S_RAW: if (got) s <= S_NEXT;
      S_WR: if (ar_v && ar_rdy && ar_we) s <= S_NEXT;
      // ca's next, and what comes after it
      S_NEXT: begin
        if (end_q) s <= S_SA0;
        else begin
          ca[26:0] <= ca[26:0] + 1'b1;
          if (hn == 2'd0) s <= S_IDLE;
          else if (hn == 2'd3) s <= src == 2'd0 && ca[3:0] == 4'hF ? S_HEAD : S_C0;
          else if (hn == 2'd2) s <= S_WAIT;
          else s <= S_C0;
          if (hn != 2'd3) hn <= hn - {1'b0, hn != 0};
        end
      end
      S_SA0: s <= S_SA1;
      S_SA1: begin
        ca[26:16] <= s_q[10:0];
        s <= S_SA2;
      end
      S_SA2: begin
        ca[15:0] <= s_q;
        if (hn == 2'd0 || stop) s <= S_IDLE;
        else if (hn == 2'd2) s <= S_WAIT;
        else s <= S_C0;
        if (hn == 2'd2) hn <= 2'd1;
      end
      S_WAIT: s <= S_NEXT;  // end_q
      S_HEAD: if (got) begin
        psq <= bb[6:0];
        hn  <= 2'd2;
        s   <= S_NEXT;
      end
      S_C0: s <= S_C1;
      S_C1: begin
        c1 <= s_q;
        s  <= S_C2;
      end
      S_C2: begin
        c2 <= s_q;
        gn <= 18'sd1 <<< psq[3:0];
        cv <= 1'b1;
        s  <= src == 2'd0 ? S_F : S_C3;
      end
      S_C3: begin
        gn <= {{2{s_q[15]}}, s_q};
        s  <= S_C4;
      end
      S_C4: begin
        gs <= {{2{s_q[15]}}, s_q};
        s  <= S_F;
      end
      // the sample: aram's or ACIN
      S_F: if (src[0] || got) begin
        if (!src[0]) gs <= src[1] ? {{2{smp[15]}}, smp} : {{3{smp[3]}}, smp[3:0], 11'h0};
        s <= S_P;
      end
      S_P: s <= S_V;
      S_V: begin
        val <= y;
        rdy <= 1'b1;
        s   <= dem ? S_SAMP : S_IDLE;
      end
      default: s <= S_IDLE;
    endcase
    // one is taken: ca's next, and the one after it
    if (take) begin
      y2  <= y1;
      y1  <= val;
      rdy <= 1'b0;
      dem <= 1'b0;
      hn  <= 2'd3;
      if (src == 2'd1) s <= S_IDLE;
      else if (end_q) begin
        s <= S_SA0;
        if (!src[0]) stop <= 1'b1;
      end else begin
        ca[26:0] <= ca[26:0] + 1'b1;
        s <= src == 2'd0 && ca[3:0] == 4'hF ? S_HEAD : cv ? S_F : S_C0;
      end
    end
    if (w_v || s == S_HEAD) cv <= 1'b0;
    if (rst) begin
      s    <= S_IDLE;
      fmt  <= '0;
      ca   <= '0;
      ea   <= '0;
      y1   <= '0;
      y2   <= '0;
      psq  <= '0;
      rdy  <= 1'b0;
      stop <= 1'b0;
      cv   <= 1'b0;
    end
  end
endmodule
