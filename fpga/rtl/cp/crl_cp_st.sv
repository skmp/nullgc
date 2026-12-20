// crl_cp_st: the state slots (docs/fpga/RTL.md 4.2, 6.12; COMMANDS.md 5.5). A ref's state header offset picks the
// slot that holds it (tags reset at every SEGMENT; the ref registered (R_RES), the match registered (R_ACT)); else a slot is loaded: one whose last ref's tile has retired (the
// sequencer's SWAPs taken, less one), least recently used first; none: a state drain (the issuer sends pf_flush
// after the refs before it, then pipe_idle), then the least recently used. The load: the header (2 beats, bounds
// 0x04), a header beat on the state port (bp_h , st_isp , st_wmask , bp_d 0xFF000000), then each group's words a
// clock each (PE , TEVC , TEVK , TEX ; pads not sent): a group the slot already holds (same pointer) is not sent, one
// another slot holds comes from the state store (4 x 192 raw words , 3 M10K), the others from DDR3 through dq w/
// every word's address byte checked (0x03 , ERR_DATA the word; a group past STATE_SIZE is 0x03 too, as the model's
// gold_state_get). The issuer holds a ref while its slot loads. Not checked (the model's gold_state_get does): the
// ISP word and WMASK against the groups (an ARM-side rule, COMMANDS.md 5.5).
module crl_cp_st
  import crl_cp_pkg::*;
(
  input  logic        clk,
  input  logic        rst,
  input  logic        go,
  input  logic        seg,       // a SEGMENT starts : no slot holds anything
  input  logic [31:0] state_base,
  input  logic [31:0] state_size,
  input  logic        sr_v,
  input  logic [31:0] sr_st,
  input  logic [8:0]  sr_k,
  output logic        sr_done,
  output logic [1:0]  sr_slot,
  input  logic [9:0]  n_sw,      // SWAPs taken this segment
  output logic        dr_req,
  input  logic        dr_ok,     // the issuer : every earlier ref and the flush sent
  input  logic        pipe_idle,
  output logic        rq_v,
  input  logic        rq_rdy,
  output logic [31:0] rq_a,
  output logic [5:0]  rq_n,
  input  logic [8:0]  dq_free,
  input  logic        dq_v,      // dq's head is a state beat
  input  logic [127:0] dq_d,
  output logic        dq_pop,
  output logic [3:0]  loading,
  output logic        idle,
  output logic        bp_v,
  output logic        bp_h,
  output logic [1:0]  bp_slot,
  output logic [31:0] bp_d,
  output logic [31:0] st_isp,
  output logic [23:0] st_wmask,
  output logic        p_drain,   // PERF 29
  output logic        p_dclk,    // PERF 30
  output logic        err_v,
  output logic [3:0]  err_c,
  output logic [31:0] err_d
);
  logic [3:0]       sv;
  logic [3:0][26:0] hdr;
  logic [3:0][8:0]  lst;
  logic [3:0][3:0]  gv;
  logic [31:0]      gpm [16]; // the slots' group pointers , {slot , group} (LUT RAM)
  logic [3:0]       pc;       // the plan's {group , slot} , L_END's group
  logic             pm;
  assign pm = gv[pc[1:0]][pc[3:2]] && gpm[{pc[1:0], pc[3:2]}] == np[pc[3:2]];
  always_ff @(posedge clk) if (st == L_END) gpm[{v, pc[1:0]}] <= np[pc[1:0]];
  logic [7:0]       lru;      // slot order , [1:0] least recently used
  // resolve
  logic [3:0] hit, fre;
  logic [1:0] hs, fs, lr;
  logic       anyh, anyf;
  logic [31:0] sq;        // the ref's header offset , registered
  logic [8:0]  sk;
  logic        hok;       // its header inside STATE_SIZE : (sq + 1) * 32 <= STATE_SIZE
  assign hok = sq < {5'd0, state_size[31:5]};
  always_comb begin
    anyh = 1'b0;
    anyf = 1'b0;
    hs   = '0;
    fs   = '0;
    for (int s = 0; s < 4; s++) begin
      hit[s] = sv[s] && hdr[s] == sq[26:0] && sq[31:27] == 0;
      fre[s] = !sv[s] || n_sw >= 10'(lst[s]) + 10'd2;
      if (hit[s]) begin
        anyh = 1'b1;
        hs   = 2'(s);
      end
    end
    // the least recently used free slot
    for (int j = 3; j >= 0; j--)
      if (fre[lru[2*j+:2]]) begin
        anyf = 1'b1;
        fs   = lru[2*j+:2];
      end
  end
  assign lr = lru[1:0];
  function automatic logic [7:0] touch(input logic [7:0] o, input logic [1:0] s);
    logic [7:0] n;
    int         j;
    j = 0;
    for (int i = 0; i < 4; i++)
      if (o[2*i+:2] != s) begin
        n[2*j+:2] = o[2*i+:2];
        j++;
      end
    n[7:6] = s;
    return n;
  endfunction

  typedef enum logic [3:0] {R_IDLE, R_RES, R_ACT, R_DRAIN, L_HRQ, L_HW, L_PLAN, L_PCHK, L_GRQ, L_HB, L_G, L_END} st_t;
  st_t         st;
  logic [1:0]  v;          // the slot being loaded
  logic [26:0] lh;
  logic [31:0] h_isp, h_wm;
  logic [3:0][31:0] np;    // the new header's group pointers
  logic [3:0][1:0]  src;   // 0 skip , 1 store , 2 ddr
  logic [3:0][1:0]  ss;    // store slot
  logic [1:0]  g, rg;      // group being sent , being asked
  logic [6:0]  gi;         // its word
  logic        hb;         // header beat 1 next
  logic [6:0]  gn [4];
  logic [3:0]  gu [4];      // its 32 byte units
  assign gu[0] = 4'd3;
  assign gu[1] = 4'd10;
  assign gu[2] = 4'd3;
  assign gu[3] = 4'd8;
  assign gn[0] = 7'd24;
  assign gn[1] = 7'd80;
  assign gn[2] = 7'd24;
  assign gn[3] = 7'd64;
  logic [7:0]  gb [4];
  assign gb[0] = 8'd0;
  assign gb[1] = 8'd24;
  assign gb[2] = 8'd104;
  assign gb[3] = 8'd128;

  // group bounds : (ptr + units) * 32 > STATE_SIZE
  logic [3:0] gbad;
  // (one group a clock in L_PLAN , registered)
  logic [26:0] ssu;
  always_ff @(posedge clk) begin
    ssu <= state_size[31:5];
    if (st == L_PLAN) gbad[pc[3:2]] <= {1'b0, np[pc[3:2]]} + 33'(gu[pc[3:2]]) > {6'd0, ssu};
  end

  logic       anyh_r, anyf_r, hok_r;
  logic [1:0] hs_r, fs_r;
  assign sr_done = st == R_ACT && go && (anyh_r || (hok_r && anyf_r)) ||
                   st == R_DRAIN && dr_ok && pipe_idle && go;
  assign sr_slot = st == R_DRAIN ? lr : anyh_r ? hs_r : fs_r;
  assign dr_req  = st == R_DRAIN;

  // memory : the header , then each ddr group
  always_comb begin
    rq_v = 1'b0;
    rq_a = state_base + {lh, 5'd0};
    rq_n = 6'd2;
    if (st == L_HRQ) rq_v = go && dq_free >= 9'd2;
    else if (st == L_GRQ) begin
      rq_a = state_base + {np[rg][26:0], 5'd0};
      rq_n = 6'({gn[rg], 2'd0} >> 4);
      rq_v = go && src[rg] == 2'd2 && 9'(rq_n) <= dq_free;
    end
  end

  // the store : 4 x 192 words ; a copy reads slot ss , writes slot v
  logic        s_re, s_we;
  logic [9:0]  s_ra, s_wa;
  logic [31:0] s_rd, s_wd;
  crl_cp_ram #(.W(32), .D(768), .LAT(2)) u_s (.clk, .we(s_we), .wa(s_wa), .wd(s_wd), .re(s_re), .ra(s_ra), .rd(s_rd));
  // the words of group g : from dq (lane gi & 3) or the store (2 clocks behind the read)
  logic        sq1, sq2;
  logic [6:0]  si1, si2;
  logic        wv;
  logic [6:0]  wi;
  logic [31:0] wdw;
  logic        ddr_g, gend;
  logic        c_v;
  logic [31:0] c_w;
  logic [7:0]  c_a;
  assign ddr_g = src[g] == 2'd2;
  assign s_re  = st == L_G && src[g] == 2'd1 && gi != gn[g];
  assign s_ra  = 10'({ss[g], 7'd0}) + 10'({ss[g], 6'd0}) + 10'(gb[g]) + 10'(gi);  // ss * 192 + ...
  assign dq_pop = st == L_G && ddr_g && dq_v && (gi[1:0] == 2'd3) && go || st == L_HW && dq_v && go;
  always_comb begin
    wv  = 1'b0;
    wi  = gi;
    wdw = dq_d[32*gi[1:0]+:32];
    if (st == L_G && ddr_g && dq_v && go) wv = 1'b1;
    else if (sq2) begin
      wv  = 1'b1;
      wi  = si2;
      wdw = s_rd;
    end
  end
  assign s_we = wv && go;
  assign s_wa = 10'({v, 7'd0}) + 10'({v, 6'd0}) + 10'(gb[g]) + 10'(wi);
  assign s_wd = wdw;
  assign gend = ddr_g ? (wv && wi == gn[g] - 7'd1) : (sq2 && si2 == gn[g] - 7'd1);

  always_ff @(posedge clk) begin
    if (rst) begin
      st      <= R_IDLE;
      sv      <= '0;
      gv      <= '0;
      lru     <= 8'b11_10_01_00;
      loading <= '0;
      bp_v    <= 1'b0;
      err_v   <= 1'b0;
      p_drain <= 1'b0;
      p_dclk  <= 1'b0;
      sq1     <= 1'b0;
      sq2     <= 1'b0;
      c_v     <= 1'b0;
    end else begin
      bp_v    <= 1'b0;
      bp_h    <= 1'b0;
      err_v   <= 1'b0;
      p_drain <= 1'b0;
      p_dclk  <= st == R_DRAIN;
      sq1     <= s_re && go;
      // the word a clock later : its address byte checked , sent unless a pad
      c_v     <= st == L_G && go && src[g] != 2'd0 && wv;
      c_w     <= wdw;
      c_a     <= gaddr(g, wi);
      if (c_v) begin
        if (c_w[31:24] != c_a) begin
          err_v <= 1'b1;
          err_c <= 4'h3;
          err_d <= c_w;
        end
        bp_v    <= c_w[31:24] != 8'hFF;
        bp_slot <= v;
        bp_d    <= c_w;
      end
      si1     <= gi;
      sq2     <= sq1 && go;
      si2     <= si1;
      if (seg) begin
        sv <= '0;
        gv <= '0;
      end
      case (st)
        R_IDLE:
          if (sr_v && go) begin
            sq <= sr_st;
            sk <= sr_k;
            st <= R_RES;
          end
        R_RES: begin
          anyh_r <= anyh;
          anyf_r <= anyf;
          hok_r  <= hok;
          hs_r   <= hs;
          fs_r   <= fs;
          st     <= R_ACT;
        end
        R_ACT:
          if (go) begin
            st <= R_IDLE;
            if (anyh_r) begin
              lst[hs_r] <= sk;
              lru       <= touch(lru, hs_r);
            end else if (!hok_r) begin
              err_v <= 1'b1;
              err_c <= 4'h4;
              err_d <= sq;
            end else if (anyf_r) begin
              v  <= fs_r;
              lh <= sq[26:0];
              st <= L_HRQ;
              hdr[fs_r]     <= sq[26:0];
              sv[fs_r]      <= 1'b1;
              lst[fs_r]     <= sk;
              loading[fs_r] <= 1'b1;
              lru           <= touch(lru, fs_r);
            end else begin
              st      <= R_DRAIN;
              p_drain <= 1'b1;
              lh      <= sq[26:0];
            end
          end
        R_DRAIN:
          if (sr_done) begin
            v  <= lr;
            st <= L_HRQ;
            hdr[lr]     <= lh;
            sv[lr]      <= 1'b1;
            lst[lr]     <= sk;
            loading[lr] <= 1'b1;
            lru         <= touch(lru, lr);
          end
        L_HRQ:
          if (rq_v && rq_rdy) begin
            st <= L_HW;
            hb <= 1'b0;
          end
        L_HW:
          if (dq_v && go) begin
            hb <= 1'b1;
            if (!hb) begin
              h_isp <= dq_d[31:0];
              h_wm  <= dq_d[63:32];
              np[0] <= dq_d[95:64];
              np[1] <= dq_d[127:96];
            end else begin
              np[2] <= dq_d[31:0];
              np[3] <= dq_d[63:32];
              st    <= L_PLAN;
              pc    <= '0;
              src   <= {4{2'd2}};
              ss    <= '0;
            end
          end
        L_PLAN: begin
          // group pc[3:2] against slot pc[1:0] : in the slot loaded , skipped ; else the lowest other slot's copy
          if (pm && pc[1:0] == v) src[pc[3:2]] <= 2'd0;
          else if (pm && src[pc[3:2]] == 2'd2) begin
            src[pc[3:2]] <= 2'd1;
            ss[pc[3:2]]  <= pc[1:0];
          end
          pc <= pc + 4'd1;
          if (pc == 4'd15) st <= L_PCHK;
        end
        L_PCHK: begin
          // a group past STATE_SIZE : 0x03 (the model's error string names the address byte)
          for (int k = 3; k >= 0; k--)
            if (gbad[k] && src[k] != 2'd0) begin
              err_v <= 1'b1;
              err_c <= 4'h3;
              err_d <= np[k];
            end
          rg <= '0;
          st <= L_GRQ;
          gv[v] <= '0;
        end
        L_GRQ:
          if (!go) ;
          else if (src[rg] != 2'd2 || rq_rdy) begin
            rg <= rg + 2'd1;
            if (rg == 2'd3) st <= L_HB;
          end
        L_HB: begin
          bp_v     <= 1'b1;
          bp_h     <= 1'b1;
          bp_slot  <= v;
          bp_d     <= 32'hFF000000;
          st_isp   <= h_isp;
          st_wmask <= h_wm[23:0];
          g        <= '0;
          gi       <= '0;
          st       <= L_G;
        end
        L_G:
          if (go) begin
            if (src[g] == 2'd0) begin
              g  <= g + 2'd1;
              gi <= '0;
              if (g == 2'd3) st <= L_END;
            end else begin
              if (s_re || (ddr_g && dq_v)) gi <= gi + 7'd1;
              if (gend) begin
                g  <= g + 2'd1;
                gi <= '0;
                pc <= '0;
                if (g == 2'd3) st <= L_END;
              end
            end
          end
        L_END: begin
          pc <= pc + 4'd1;
          if (pc[1:0] == 2'd3) begin
            gv[v]      <= 4'hF;
            loading[v] <= 1'b0;
            st         <= R_IDLE;
          end
        end
        default: st <= R_IDLE;
      endcase
    end
  end
  assign idle = st == R_IDLE;
endmodule
