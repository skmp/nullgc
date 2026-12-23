// crl_cp_st: the state slots (docs/fpga/RTL.md 4.2, 6.12; COMMANDS.md 5.5). A ref's state header offset picks the
// slot that holds it (tags reset at every SEGMENT; the ref registered (R_RES), the match registered (R_ACT)); else a
// slot is loaded: one whose last ref's tile has retired (the sequencer's SWAPs taken, less one), least recently used
// first; none: a state drain (the issuer sends pf_flush after the refs before it, then pipe_idle), then the least
// recently used. The load: the header (2 beats, bounds 0x04; a group past STATE_SIZE 0x03, ERR_DATA its pointer, as
// the model's gold_state_get), a header beat on the state port (bp_h , st_isp , st_wmask , bp_d 0xFF000000), then each
// group's words a clock each (PE , TEVC , TEVK , TEX ; pads not sent): a group the slot already holds (same pointer)
// is not sent, the others come from DDR3 through dq w/ every word's address byte checked (0x03 , ERR_DATA the word).
// The header's last two words (a draw's counts, what its texcoords divide by, the scissor offset) stay here for the setup
// unit's jobs (crl_cp_rec).
// r0: no copy between slots (no state store). STATE_SIZE is taken as at most 256 MB (r0's DDR3 window): pointers and
// offsets are 23 bits. The issuer holds a ref while its slot loads. Not checked (the model's gold_state_get does):
// the ISP word and WMASK against the groups (an ARM-side rule, COMMANDS.md 5.5).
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
  output logic [27:0] rq_a,
  output logic [5:0]  rq_n,
  input  logic [8:0]  dq_free,
  input  logic        dq_v,      // dq's head is a state beat
  input  logic [127:0] dq_d,
  output logic        dq_pop,
  // the slots' draw words (the header's words 6 , 7) : {ntex , ncol , qo , ofs_x , ofs_y} , known a while after sr_done
  output logic [28:0] dw [4],
  output logic [3:0]  dw_v,
  // the slot's state makes texture requests (a TEV stage w/ a texture , or an indirect stage) ; tx_v : known (loaded)
  output logic [3:0]  tx,
  output logic [3:0]  tx_v,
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
  // the slot arrays unpacked: a mux (sv2v's packed index is a multiply , a DSP in quartus)
  (* ramstyle = "logic" *) logic [22:0] hdr [4];
  (* ramstyle = "logic" *) logic [8:0]  lst [4];
  logic [3:0][3:0]  gv;
  logic [22:0]      gpm [16]; // the slots' group pointers , {slot , group} (LUT RAM)
  logic [1:0]       pc;       // L_PLAN's / L_END's group
  logic [23:0]      ssu;      // STATE_SIZE / 32 , at most 2^23
  logic [7:0]       lru;      // slot order , [1:0] least recently used
  always_ff @(posedge clk) begin
    ssu   <= state_size[31:28] != 0 ? 24'h800000 : {1'b0, state_size[27:5]};
    nsw2  <= n_sw - 10'd2;
    fre_r <= fre;
  end
  // resolve
  logic [3:0] hit, fre, fre_r;
  logic [9:0] nsw2;       // n_sw - 2 : slot s retired once nsw2 >= its last tile (n_sw >= 2)
  logic [1:0] hs, fs, lr;
  logic       anyh, anyf;
  logic [31:0] sq;        // the ref's header offset , registered
  logic [8:0]  sk;
  logic        hok;       // its header inside STATE_SIZE : (sq + 1) * 32 <= STATE_SIZE
  assign hok = sq[31:24] == 0 && sq[23:0] < ssu;
  always_comb begin
    anyh = 1'b0;
    anyf = 1'b0;
    hs   = '0;
    fs   = '0;
    for (int s = 0; s < 4; s++) begin
      hit[s] = sv[s] && hdr[s] == sq[22:0] && sq[31:23] == 0;
      fre[s] = !sv[s] || n_sw >= 10'd2 && nsw2 >= 10'(lst[s]);
      if (hit[s]) begin
        anyh = 1'b1;
        hs   = 2'(s);
      end
    end
    // the least recently used free slot (fre registered : a slot given out shows a clock later , R_RES comes 2 after)
    for (int j = 3; j >= 0; j--)
      if (fre_r[lru[2*j+:2]]) begin
        anyf = 1'b1;
        fs   = lru[2*j+:2];
      end
  end
  assign lr = lru[1:0];
  function automatic logic [7:0] touch(input logic [7:0] o, input logic [1:0] s);
    logic [7:0] n;
    int         j;
    n = o;      // every bit set below while o is an order (a latch in Quartus w/o it)
    j = 0;
    for (int i = 0; i < 4; i++)
      if (o[2*i+:2] != s) begin
        n[2*j+:2] = o[2*i+:2];
        j++;
      end
    n[7:6] = s;
    return n;
  endfunction

  typedef enum logic [3:0] {R_IDLE, R_RES, R_ACT, R_DRAIN, L_HRQ, L_HW, L_PLAN, L_GRQ, L_HB, L_G, L_END} st_t;
  st_t         st;
  logic [1:0]  v;          // the slot being loaded
  (* ramstyle = "logic" *) logic [22:0] np [4];  // the new header's group pointers
  logic [3:0]  sk_g;       // the group is skipped (the slot holds it)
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

  // the skip compared a clock after L_PLAN's (sk_g[3] lands in L_GRQ's first clock , wanted from its fourth)
  logic        pv, pg;
  logic [1:0]  pcq;
  logic [22:0] pgm, pnq;
  always_ff @(posedge clk) begin
    if (st == L_END) gpm[{v, pc}] <= np[pc];
    pv  <= st == L_PLAN;
    pg  <= gv[v][pc];
    pgm <= gpm[{v, pc}];
    pnq <= np[pc];
    pcq <= pc;
    if (pv) sk_g[pcq] <= pg && pgm == pnq;
  end

  // group bounds : (ptr + units) * 32 > STATE_SIZE , summed in L_PLAN a group a clock (ps) , compared the clock after
  // (chk) ; a pointer of 2^23 or more (big) is past it , its raw word kept for ERR_DATA (the first of them)
  logic [3:0]  big;
  logic        bk, perr, chk, pbig, chk2, pov;
  logic [31:0] pd2;
  logic [23:0] ps;
  logic [22:0] pnp;
  logic [31:0] braw, p0, p1;
  assign p0 = hb ? dq_d[31:0] : dq_d[95:64];
  assign p1 = hb ? dq_d[63:32] : dq_d[127:96];

  logic       anyh_r, anyf_r, hok_r;
  logic [1:0] hs_r, fs_r;
  // the drain : the issuer's dr_ok and pipe_idle a clock old (drq ; both hold while R_DRAIN : nothing is issued)
  logic       drq;
  always_ff @(posedge clk) drq <= !rst && st == R_DRAIN && dr_ok && pipe_idle;
  assign sr_done = st == R_ACT && go && (anyh_r || (hok_r && anyf_r)) ||
                   st == R_DRAIN && drq && go;
  assign sr_slot = st == R_DRAIN ? lr : anyh_r ? hs_r : fs_r;
  assign dr_req  = st == R_DRAIN;

  // memory : the header , then each ddr group ; the addresses summed a clock ahead (sq is set in R_IDLE , 2 clocks
  // before L_HRQ ; np in L_HW , 4 before L_GRQ)
  logic [22:0]      hq_a;
  logic [22:0]      gq_a [4];
  always_ff @(posedge clk) begin
    hq_a <= state_base[27:5] + sq[22:0];
    for (int i = 0; i < 4; i++) gq_a[i] <= state_base[27:5] + np[i];
  end
  always_comb begin
    rq_v = 1'b0;
    rq_a = {hq_a, 5'd0};
    rq_n = 6'd2;
    if (st == L_HRQ) rq_v = go && dq_free >= 9'd2;
    else if (st == L_GRQ) begin
      rq_a = {gq_a[rg], 5'd0};
      rq_n = 6'({gn[rg], 2'd0} >> 4);
      rq_v = go && !sk_g[rg] && 9'(rq_n) <= dq_free;
    end
  end

  // the words of group g from dq (lane gi & 3) , checked and sent a clock later
  logic        c_v;
  logic [31:0] c_w;
  logic [7:0]  c_a;
  logic        gw;
  assign gw     = st == L_G && !sk_g[g] && dq_v && go;
  assign dq_pop = gw && gi[1:0] == 2'd3 || st == L_HW && dq_v && go;

  always_ff @(posedge clk) begin
    if (rst) begin
      st      <= R_IDLE;
      sv      <= '0;
      gv      <= '0;
      lru     <= 8'b11_10_01_00;
      loading <= '0;
      dw_v    <= '0;
      bp_v    <= 1'b0;
      err_v   <= 1'b0;
      p_drain <= 1'b0;
      p_dclk  <= 1'b0;
      c_v     <= 1'b0;
      chk     <= 1'b0;
      chk2    <= 1'b0;
    end else begin
      chk     <= st == L_PLAN;
      chk2    <= chk;
      pov     <= pbig || ps > ssu;
      pd2     <= pbig ? braw : {9'd0, pnp};
      bp_v    <= 1'b0;
      bp_h    <= 1'b0;
      err_v   <= 1'b0;
      p_drain <= 1'b0;
      p_dclk  <= st == R_DRAIN;
      // the word a clock later : its address byte checked , sent unless a pad
      c_v     <= gw;
      c_w     <= dq_d[32*gi[1:0]+:32];
      c_a     <= gaddr(g, gi);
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
      // past STATE_SIZE : 0x03 (the model's error string names the address byte) , the first (a group the slot keeps
      // was checked when loaded : this segment's size)
      // (compared at chk , raised at chk2)
      if (chk2 && !perr && pov) begin
        perr  <= 1'b1;
        err_v <= 1'b1;
        err_c <= 4'h3;
        err_d <= pd2;
      end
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
              st <= L_HRQ;
              hdr[fs_r]     <= sq[22:0];
              sv[fs_r]      <= 1'b1;
              lst[fs_r]     <= sk;
              loading[fs_r] <= 1'b1;
              dw_v[fs_r]    <= 1'b0;
              lru           <= touch(lru, fs_r);
            end else begin
              st      <= R_DRAIN;
              p_drain <= 1'b1;
            end
          end
        R_DRAIN:
          if (sr_done) begin
            v  <= lr;
            st <= L_HRQ;
            hdr[lr]     <= sq[22:0];
            sv[lr]      <= 1'b1;
            lst[lr]     <= sk;
            loading[lr] <= 1'b1;
            dw_v[lr]    <= 1'b0;
            lru         <= touch(lru, lr);
          end
        L_HRQ:
          if (rq_v && rq_rdy) begin
            st <= L_HW;
            hb <= 1'b0;
            bk <= 1'b0;
          end
        L_HW:
          if (dq_v && go) begin
            // the header : ISP word , WMASK (the units take them only w/ bp_h) , the group pointers
            hb <= 1'b1;
            if (!hb) begin
              st_isp   <= dq_d[31:0];
              st_wmask <= dq_d[55:32];
              np[0]    <= dq_d[86:64];
              np[1]    <= dq_d[118:96];
            end else begin
              np[2] <= dq_d[22:0];
              np[3] <= dq_d[54:32];
              // (dw[v] : quartus multiplies the index , the port is one packed word there)
              for (int i = 0; i < 4; i++)
                if (v == 2'(i)) dw[i] <= {dq_d[67:64], dq_d[69:68], dq_d[72], dq_d[106:96], dq_d[122:112]};
              dw_v[v] <= 1'b1;
              st    <= L_PLAN;
              pc    <= '0;
            end
            big[{hb, 1'b0}] <= p0[31:23] != 0;
            big[{hb, 1'b1}] <= p1[31:23] != 0;
            if (!bk && (p0[31:23] != 0 || p1[31:23] != 0)) begin
              bk   <= 1'b1;
              braw <= p0[31:23] != 0 ? p0 : p1;
            end
            perr <= 1'b0;
          end
        L_PLAN: begin
          // group pc : the slot holds it at the same pointer : skipped ; its bound summed
          ps       <= 24'(np[pc]) + 24'(gu[pc]);
          pbig     <= big[pc];
          pnp      <= np[pc];
          pc       <= pc + 2'd1;
          if (pc == 2'd3) begin
            rg    <= '0;
            st    <= L_GRQ;
            gv[v] <= '0;
          end
        end
        L_GRQ:
          if (!go) ;
          else if (sk_g[rg] || (rq_v && rq_rdy)) begin
            rg <= rg + 2'd1;
            if (rg == 2'd3) st <= L_HB;
          end
        L_HB: begin
          bp_v    <= 1'b1;
          bp_h    <= 1'b1;
          bp_slot <= v;
          bp_d    <= 32'hFF000000;
          g       <= '0;
          gi      <= '0;
          st      <= L_G;
        end
        L_G:
          if (go) begin
            if (sk_g[g] || (dq_v && gi == gn[g] - 7'd1)) begin
              g  <= g + 2'd1;
              gi <= '0;
              pc <= '0;
              if (g == 2'd3) st <= L_END;
            end else if (dq_v) gi <= gi + 7'd1;
          end
        L_END: begin
          pc <= pc + 2'd1;
          if (pc == 2'd3) begin
            gv[v]      <= 4'hF;
            loading[v] <= 1'b0;
            st         <= R_IDLE;
          end
        end
        default: st <= R_IDLE;
      endcase
    end
  end
  // ============================================================ texture requests ?
  // GENMODE is the TEVC group's first word , the TEV orders (0x28-0x2F , two stages each) come later in it ; a group the
  // slot keeps keeps its bit . loading falls at the earliest 4 clocks (L_END) after the last word left dq
  logic [3:0] gm_n;       // stages - 1
  always_ff @(posedge clk) begin
    tx_v <= rst ? 4'd0 : ~loading;
    if (bp_v && !bp_h) begin
      if (bp_d[31:24] == 8'h00) begin
        gm_n        <= bp_d[13:10];
        tx[bp_slot] <= bp_d[18:16] != 0;
      end
      if (bp_d[31:27] == 5'b00101 && (bp_d[6] && {bp_d[26:24], 1'b0} <= gm_n || bp_d[18] && {bp_d[26:24], 1'b1} <= gm_n))
        tx[bp_slot] <= 1'b1;
    end
  end
  assign idle = st == R_IDLE;
endmodule
