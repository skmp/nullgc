// crl_dsp_seq: fetch, D, the stacks, loops and exceptions (dsp_exec.cpp dsp_exec, exec_ctl). Fetch guesses only the ends of
// loop blocks: the words it brings carry their address, D takes one when it is npc's and else fetches npc. So D decides
// everything in order. An instruction leaves D (d_go) when nothing before it still owes it a value; the kinds that change
// the flow, the stacks or sr are done here, w/ a uop where they need a register (ph).
module crl_dsp_seq
  import crl_dsp_pkg::*;
(
  input  logic        clk,
  input  logic        rst,
  input  logic [15:0] boot,     // where it starts
  input  logic        run,
  // instruction memory: the word at fa, a clock later in q (held w/o fre)
  output logic [15:0] fa,
  output logic        fre,
  input  logic [15:0] q,
  // D
  output logic        d_go,
  output uop_t        d,
  output uop_t        d_op,     // d, but what D's own uops change is in d only: what the A stage's addresses need, early
  output logic [15:0] d_imm,
  output logic [15:0] d_abs,
  // the stages after it
  input  logic        a_v,
  input  uop_t        a,
  input  logic        a_hold,
  input  logic        a_blk,    // what comes next waits for the hardware register access in A or R
  input  logic        r_v,
  input  uop_t        r,
  input  logic [15:0] r_a,
  input  logic        il,       // R reads instruction memory at il_a
  input  logic [15:0] il_a,
  input  logic        e_v,
  input  uop_t        e,
  input  logic        w_v,
  input  logic [15:0] w,
  input  logic [15:0] wq,
  input  logic [7:0]  cr,
  input  logic [15:0] sr,
  output logic        sr_we,
  output logic [15:0] sr_d,
  output logic [1:0]  p_sel,
  input  logic [15:0] p_q,
  // exceptions of the accelerator (3, 4, 5) and the CPU (7)
  input  logic [7:0]  x_set,
  output logic        halt
);
  // fetch
  logic [15:0] fpc, fnx, q_pc, ir, ir_pc, npc /*verilator public_flat_rw*/, rd_a;
  logic        f_in, f_sq, q_v /*verilator public_flat_rw*/, q_sq, ir_v /*verilator public_flat_rw*/, rd_v, lp, adv;
  pd_t         pd, q_pd;
  uop_t        u;
  imm_t        is;
  crl_dsp_dec u_dec (.w(q), .pd(q_pd), .op(ir), .u, .is);

  // the stacks
  logic [3:0]  push, pop, set, some, serr;
  logic [15:0] sd [4];
  logic [15:0] so [4];
  logic [15:0] st [4];
  crl_dsp_stk #(.N(8)) u_st0 (.clk, .rst, .push(push[0]), .pop(pop[0]), .set(set[0]), .d(sd[0]), .old(so[0]), .top(st[0]), .some(some[0]), .err(serr[0]));
  crl_dsp_stk #(.N(4)) u_st1 (.clk, .rst, .push(push[1]), .pop(pop[1]), .set(set[1]), .d(sd[1]), .old(so[1]), .top(st[1]), .some(some[1]), .err(serr[1]));
  crl_dsp_stk #(.N(4)) u_st2 (.clk, .rst, .push(push[2]), .pop(pop[2]), .set(set[2]), .d(sd[2]), .old(so[2]), .top(st[2]), .some(some[2]), .err(serr[2]));
  crl_dsp_stk #(.N(4)) u_st3 (.clk, .rst, .push(push[3]), .pop(pop[3]), .set(set[3]), .d(sd[3]), .old(so[3]), .top(st[3]), .some(some[3]), .err(serr[3]));

  logic [1:0]  ph /*verilator public_flat_rd*/, ph_n;
  logic [15:0] rep /*verilator public_flat_rw*/;
  logic        le /*verilator public_flat_rd*/, fresh /*verilator public_flat_rw*/;
  logic [7:0]  exc /*verilator public_flat_rw*/;
  logic [1:0]  xw /*verilator public_flat_rw*/;
  logic        ck /*verilator public_flat_rw*/, xn /*verilator public_flat_rw*/;
  logic        fin /*verilator public_flat_rd*/, xt /*verilator public_flat_rd*/;
  logic [2:0]  xi /*verilator public_flat_rd*/;

  // what the pipeline still owes
  // {cr, wr, ix, ar}
  function automatic logic [3:0] wagu(input logic we, input logic [4:0] dr);
    return {dr == 5'h12, dr[4:2] == 3'd2, dr[4:2] == 3'd1, dr[4:2] == 3'd0} & {4{we}};
  endfunction
  logic [3:0] ga, gr, gi, gu;
  logic h_agu, h_ac, h_ax, h_fl, dr3, dr4, q2, hz, cc, tk;
  // the address registers are written at the end of R, an immediate at A's. An address is read in A, the rest in D; a
  // value read in A is forwarded
  assign ga    = wagu(a_v && a.we, a.dr);
  assign gr    = wagu(r_v && r.we, r.dr);
  assign gi    = wagu(a_v && a.agw, a.dr);
  assign gu    = {pd.ucr, pd.uwr, pd.uix, 1'b0};
  assign h_agu = (gu & (ga | gr | gi)) != 0 || (pd.agu && ga[0] && (a.dr[1:0] == pd.ga || (pd.ag3 && a.dr[1:0] == 2'd3)));
  assign h_ac  = pd.rac && a_v && (a.acw || (a.we && a.dr[4] && a.dr[4:2] != 3'b110));
  assign h_ax  = pd.rax && a_v && a.we && a.dr[4:2] == 3'b110;
  assign h_fl  = (a_v && (a.fw || a.lzw)) || (r_v && (r.fw || r.lzw)) || (e_v && (e.fw || e.lzw)) || w_v;
  assign dr3   = !a_v && !r_v && !e_v;
  assign dr4   = dr3 && !w_v;
  assign q2    = !pd.two || (q_v && q_sq);
  assign hz    = h_agu || h_ac || h_ax || !q2;

  always_comb begin
    unique case (ir[3:1])
      3'd0: cc = sr[1] == sr[3];
      3'd1: cc = sr[1] == sr[3] && !sr[2];
      3'd2: cc = !sr[2];
      3'd3: cc = !sr[0];
      3'd4: cc = !sr[4];
      3'd5: cc = (sr[4] || sr[5]) && !sr[2];
      3'd6: cc = !sr[6];
      3'd7: cc = sr[1];
    endcase
    tk = (ir[0] ? !cc : cc) || !pd.cc;
  end

  // exceptions, between instructions, not in a loop / loopi
  logic [7:1] xe;
  logic       xh;
  assign xe = {exc[7] && sr[11], 1'b0, exc[5] && sr[9], exc[4] && sr[9], exc[3] && sr[9], 1'b0, exc[1] && xw <= 2'd1};
  assign xh = ck && rep == 0 && xe != 0;
  always_comb begin
    xi = 3'd7;
    for (int i = 6; i > 0; i--) if (xe[i]) xi = 3'(i);
  end
  assign xt = xh && ph == 0 && !le && run && dr4 && !a_blk;

  // D
  logic        ok, iss, jmp, skip, isj, isb, bn, atend, lend, more, seq2, h_p, pr4 /*verilator public_flat_rw*/;
  logic [15:0] cnt, pcn, sbm;
  assign ok   = ir_v && ir_pc == npc && !le && (ph != 0 || (run && !xh)) && !a_blk && !a_hold;
  assign isj  = pd.k == K_J || pd.k == K_CALL || pd.k == K_RET || pd.k == K_RTI || pd.k == K_JR || pd.k == K_CALLR;
  assign isb  = pd.k == K_BLOOP || pd.k == K_BLOOPI;
  assign cnt  = pd.k == K_LOOPI || pd.k == K_BLOOPI ? {8'h0, ir[7:0]} : wq;
  assign bn   = cnt == 0;
  // the product's registers: R reads m2, D all of them, the last multiplication and moves are over by then
  assign h_p  = (a_v && (a.mul || (a.we && a.dr[4:2] == 3'b101))) || (pd.prd && ((r_v && (r.mul || (r.we && r.dr[4:2] == 3'b101))) ||
                (e_v && (e.mul || (e.we && e.dr[4:2] == 3'b101)))));
  assign pcn  = ir_pc + (seq2 ? 16'd2 : 16'd1);
  // for fin's clock
  assign skip = pd.k == K_IF ? !tk : (pd.k == K_LOOP || pd.k == K_LOOPI) && bn;
  assign seq2 = pd.two || skip;
  // where to, if it goes on (fin): w/o fin, which is late
  always_comb begin
    unique case (pd.k)
      K_J, K_CALL, K_RET:    jmp = ir_v && tk;
      K_RTI, K_JR, K_CALLR:  jmp = ir_v && ph != 0;
      default:               jmp = 1'b0;
    endcase
    unique case (pd.k)
      K_RET, K_RTI:  rd_a = st[0];
      K_JR, K_CALLR: rd_a = r_a;
      default:       rd_a = q;
    endcase
  end
  assign sbm  = 16'h0040 << ir[2:0];
  always_comb begin
    fin   = 1'b0;
    iss   = 1'b0;
    ph_n  = ph;
    d     = u;
    push  = '0;
    pop   = '0;
    set   = '0;
    halt  = 1'b0;
    sr_we = 1'b0;
    sr_d  = st[1];
    sd[0] = pcn;
    sd[1] = sr;
    sd[2] = q;
    sd[3] = cnt;
    for (int i = 0; i < 4; i++) so[i] = st[i];
    if (ok)
      unique case (pd.k)
        K_OP: if (!hz) begin iss = 1'b1; fin = 1'b1; end
        K_IF: if (!(pd.cc && h_fl) && (tk || q_v)) fin = 1'b1;
        K_J, K_CALL: if (!(pd.cc && h_fl) && q2) begin
          fin = 1'b1;
          push[0] = tk && pd.k == K_CALL;
        end
        K_RET: if (!(pd.cc && h_fl)) begin
          fin = 1'b1;
          pop[0] = tk;
        end
        K_RTI: begin
          if (ph == 0) begin
            if (dr4) begin
              fin = !tk;
              ph_n = tk ? 2'd1 : 2'd0;
              sr_we = tk;
              pop[1] = tk;
            end
          end else begin
            fin = 1'b1;
            pop[0] = 1'b1;
          end
        end
        K_JR, K_CALLR: begin
          if (ph == 0) begin
            if (!(pd.cc && h_fl) && !h_agu) begin
              fin = !tk;
              iss = tk;
              ph_n = tk ? 2'd1 : 2'd0;
            end
          end else if (r_v && !a_v) begin
            fin = 1'b1;
            push[0] = pd.k == K_CALLR;
          end
        end
        K_LOOPI, K_BLOOPI, K_LOOP, K_BLOOP: begin
          if (ph == 0 && (pd.k == K_LOOP || pd.k == K_BLOOP)) begin
            if (!h_agu && !h_ax && (is == I_W || dr4)) begin
              iss = 1'b1;
              ph_n = 2'd1;
              pop[ir[1:0]] = is == I_ST;
            end
          end else if (dr3 || pd.k == K_LOOPI || pd.k == K_BLOOPI) begin
            if (isb ? q2 : (q_v || !bn)) begin
              fin = 1'b1;
              if (isb && !bn) begin
                push[0] = 1'b1;
                push[2] = 1'b1;
                push[3] = 1'b1;
              end
            end
          end
        end
        K_HALT: if (dr4) begin fin = 1'b1; halt = 1'b1; end
        K_ILRR: if (ph == 0) begin
          if (!h_agu) begin iss = 1'b1; ph_n = 2'd1; end
        end else fin = dr3;
        K_SB: if (dr4) begin
          fin = 1'b1;
          sr_we = ir[2:0] != 3'd7;
          sr_d = ir[8] ? sr | sbm : sr & ~sbm;
        end
        // stacks, sr: alone. The product: a write needs it as its four registers first, m2 goes through the multiplier
        K_SPC: if (!hz && (pd.slw ? dr4 : ph[1] || !(h_p && (pd.prd || pd.pwr)))) begin
          if (ph == 0 && pd.pwr && !pr4) begin
            iss = 1'b1;
            ph_n = 2'd1;
            d = '0;
            d.mul = 1'b1;
            d.ma = MA_M2;
            d.mb = MB_M2;
            d.pexp = 1'b1;
          end else if (!ph[1]) begin
            iss = 1'b1;
            ph_n = pd.pwr && u.dr[1:0] == 2'd3 ? 2'd2 : 2'd3;
            fin  = ph_n == 2'd3 && !pd.slw;
            pop[ir[1:0]] = is == I_ST;
          end else if (ph == 2'd2) begin
            // w is in wq when this one is in R
            if (!a_v) begin
              iss = 1'b1;
              ph_n = 2'd3;
              fin = !pd.slw;
            end
            d = '0;
            d.mul = 1'b1;
            d.ma = MA_W;
            d.mb = MB_M2;
          end else fin = 1'b1;
        end
        default: ;
      endcase
    if (fin) ph_n = 2'd0;
    // a move to a stack, D waits for it
    if (e_v && e.we && e.dr[4:2] == 3'b011) begin
      push[e.dr[1:0]] = e.dr[1:0] != 2'd2;
      sd[0] = w;
      sd[1] = w;
      sd[3] = w;
    end
    // the block's last word: around, or out
    if (lend) begin
      set[3] = more;
      sd[3]  = st[3] - 1'b1;
      so[3]  = '0;
      pop[0] = !more;
      pop[2] = !more;
      pop[3] = !more;
    end
    if (xt) begin
      push[1:0] = 2'b11;
      sd[0] = npc;
      sd[1] = sr;
    end
  end
  assign d_go  = iss;
  assign d_op  = u;
  assign more  = st[3] != 16'd1;
  assign atend = some[2] && st[2] == (seq2 ? ir_pc + 16'd1 : ir_pc) && !(fresh && !pd.two) && !isb && rep[15:1] == 0;
  assign lend  = le || (fin && !isj && atend);

  always_comb begin
    unique case (is)
      I_W:  d_imm = q;
      I_B:  d_imm = {{8{ir[7]}}, ir[7:0]};
      I_ST: d_imm = st[ir[1:0]];
      I_SR: d_imm = sr;
      I_CR: d_imm = {8'h0, cr};
      default: d_imm = p_q;
    endcase
    d_abs = ir[15:12] == 4'd0 ? q : {ir[13] ? cr : 8'hFF, ir[7:0]};
  end
  assign p_sel = ir[1:0];

  // fetch: the next is fpc, + 1 w/ f_in (a late fa has no adder behind it): npc when D has another word or none is on its way
  logic bad, eat, last;
  assign bad  = !le && !il && ph == 0 && (ir_v ? ir_pc != npc || (pd.two && q_v && !q_sq) : !q_v);
  assign eat  = fin && rep[15:1] == 0;
  assign adv  = !ir_v || eat;
  assign rd_v = (fin && jmp) || bad;
  assign fre  = rd_v || adv || il;
  // bad and fin exclude each other, and a jump that waits doesn't fetch
  assign fa   = il ? il_a : bad ? npc : jmp ? rd_a : fnx;
  assign fnx  = fpc + 16'(f_in);
  // the last turn: the count may be going down right now
  assign last = st[3] == 16'd1 || (st[3] == 16'd2 && lend);
  assign lp   = some[2] && fnx == st[2] && !last;

  always_ff @(posedge clk) begin
    if (rd_v || adv) begin
      if (!ir_v || eat) begin
        ir    <= q;
        pd    <= q_pd;
        ir_pc <= q_pc;
      end
      ir_v <= !rd_v && q_v && !(eat && seq2);
      q_v  <= 1'b1;
      q_pc <= bad ? npc : jmp ? rd_a : fnx;
      q_sq <= f_sq;
      fpc  <= !rd_v && lp ? st[0] : fa;
      f_in <= rd_v || !lp;
      f_sq <= rd_v || !lp;
    end
    // the word that was in q again
    if (il && q_v) begin
      q_v  <= 1'b0;
      fpc  <= q_pc;
      f_in <= 1'b0;
      f_sq <= q_sq;
    end
    ph <= ph_n;
    le <= fin && isj && atend;
    if (fin) begin
      if (rep[15:1] == 0) begin
        npc   <= jmp ? rd_a : isb && bn ? q + 16'd1 : pcn;
        fresh <= isb && !bn;
      end
      if (rep != 0) rep <= rep - 1'b1;
      if ((pd.k == K_LOOP || pd.k == K_LOOPI) && !bn) rep <= cnt;
    end
    if (lend && more && !le) npc <= st[0];
    // exceptions. a pop of an empty st2 raises none
    if (fin) begin
      ck <= 1'b1;
      xn <= 1'b0;
      if (ck && !xn && rep == 0 && xw != 0) xw <= xw - 1'b1;
    end
    for (int i = 0; i < 8; i++) if (x_set[i]) exc[i] <= 1'b1;
    if ((serr & {1'b1, push[2], 2'b11}) != 0 && !exc[1] && !xt) begin
      exc[1] <= 1'b1;
      xw     <= 2'd2;
      xn     <= !fin && !le;
    end
    if (xt) begin
      exc[xi] <= 1'b0;
      npc     <= {12'h0, xi, 1'b0};
      ck      <= 1'b0;
      if (xw != 0) xw <= xw - 1'b1;
    end
    if (d_go && d.mul) pr4 <= d.mb == MB_M2;  // the product is its four registers
    if (rst) begin
      pr4   <= 1'b0;
      ir_v  <= 1'b0;
      q_v   <= 1'b0;
      ph    <= '0;
      le    <= 1'b0;
      rep   <= '0;
      fresh <= 1'b0;
      exc   <= '0;
      xw    <= '0;
      ck    <= 1'b1;
      xn    <= 1'b0;
      npc   <= boot;
    end
  end
endmodule
