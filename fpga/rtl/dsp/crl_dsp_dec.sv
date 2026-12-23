// crl_dsp_dec: decode. pd: from the word as it comes out of instruction memory, a clock before D. u: the uop_t of the
// instruction in D. Combinational. The instruction table is src/gc/dsp/dsp_isa.h; an opcode that isn't there does its
// parallel half only.
module crl_dsp_dec
  import crl_dsp_pkg::*;
(
  input  logic [15:0] w,
  output pd_t         pd,
  input  logic [15:0] op,
  output uop_t        u,
  output imm_t        is
);
  // st, sr and the product: moves the sequencer waits for
  function automatic logic spc(input logic [4:0] r);
    return r[4:2] == 3'b011 || r == 5'h13 || r[4:2] == 3'b101;
  endfunction
  function automatic logic agu(input logic [4:0] r);
    return (!r[4] && r[3:2] != 2'd3) || r == 5'h12;
  endfunction
  function automatic logic axr(input logic [4:0] r);
    return r[4:2] == 3'b110;
  endfunction

  logic [7:0] wx;
  logic [4:0] w_s, w_d;
  logic       w_sv, w_dv;
  always_comb begin
    pd   = '0;
    wx   = w[15:12] == 4'd3 ? {1'b0, w[6:0]} : w[7:0];
    w_s  = w[4:0];
    w_d  = w[4:0];
    pd.ga = w[1:0];
    w_sv = 1'b0;
    w_dv = 1'b0;
    pd.k = K_OP;
    if (w[15:12] == 4'd0) begin
      if (w[11:8] == 4'd0) begin
        unique case (w[7:5])
          3'd0: begin pd.agu = w[4:2] != 0; pd.uwr = pd.agu; pd.uix = w[4:2] >= 3'd3; end
          3'd1: if (w[4:0] == 5'd1) pd.k = K_HALT;
          3'd2: begin pd.k = K_LOOP; w_sv = 1'b1; end
          3'd3: begin pd.k = K_BLOOP; pd.two = 1'b1; w_sv = 1'b1; end
          3'd4: begin pd.two = 1'b1; w_dv = 1'b1; end
          3'd6: begin pd.two = 1'b1; w_dv = 1'b1; end
          3'd7: begin pd.two = 1'b1; w_sv = 1'b1; end
          default: ;
        endcase
      end else if (w[11:9] == 3'd1) begin
        if (w[3:0] == 4'd0 && w[7:4] != 4'd1 && !w[4]) pd.two = w[7:5] != 3'd7;
        if (w[7:4] == 4'd1) begin pd.k = K_ILRR; pd.agu = 1'b1; pd.uwr = 1'b1; pd.uix = w[3:2] == 2'd3; end
        if (w[8:0] == 9'h0CA || w[8:0] == 9'h0CB) pd.rac = 1'b1;
        if (!w[8] && w[4] && w[7:5] != 3'd0) begin
          unique case (w[7:5])
            3'd3: pd.k = K_IF;
            3'd4: begin pd.k = K_J; pd.two = 1'b1; end
            3'd5: begin pd.k = K_CALL; pd.two = 1'b1; end
            3'd6: pd.k = K_RET;
            3'd7: pd.k = K_RTI;
            default: ;
          endcase
          pd.cc = w[7:5] >= 3'd3 && w[3:0] != 4'd15;
        end
      end
    end else if (w[15:12] == 4'd1) begin
      unique casez (w[11:8])
        4'h0: pd.k = K_LOOPI;
        4'h1: begin pd.k = K_BLOOPI; pd.two = 1'b1; end
        4'h2, 4'h3: pd.k = K_SB;
        4'h6: pd.two = 1'b1;
        4'h7: begin pd.k = w[4] ? K_CALLR : K_JR; pd.cc = w[3:0] != 4'd15; pd.rag = 1'b1; end
        4'b10??: begin pd.agu = 1'b1; pd.ga = w[6:5]; pd.uwr = w[8:7] != 0; pd.uix = w[8:7] == 2'd3; w_sv = w[9]; w_dv = !w[9]; end
        4'b11??: begin w_sv = 1'b1; w_dv = 1'b1; w_d = w[9:5]; end
        default: ;
      endcase
    end else if (w[15:12] == 4'd2) begin
      pd.ucr = 1'b1;
    end else begin
      pd.agu = wx[7:4] != 4'd1 && wx[7:2] != 6'd0;
      if (wx[7]) begin
        pd.ag3 = 1'b1;
        pd.ga  = !wx[6] ? 2'd0 : wx[1:0] == 2'd3 ? {1'b0, wx[5]} : wx[1:0];
      end
      pd.uwr = pd.agu;
      pd.uix = wx[7:4] == 4'd0 ? wx[3:2] == 2'd3 : wx[2] || (wx[7] && wx[3]);
      unique case (w[15:12])
        4'd3: begin pd.rac = w[7] && w[11:10] == 2'd3; pd.rax = w[11:10] != 2'd3; end
        4'd4, 4'd5, 4'd6: pd.rax = w[11:10] != 2'd3;
        4'd7: pd.rax = w[11:10] == 2'd0;
        4'd8: pd.rax = w[11:8] == 4'd3 || w[11:9] == 3'd3;
        4'd9, 4'd10, 4'd11: pd.rax = w[10:8] != 3'd1;
        4'd12, 4'd13: begin pd.rax = 1'b1; pd.rac = w[10:8] != 3'd1; end
        4'd14: begin pd.rax = 1'b1; pd.rac = w[11]; end
        default: pd.rax = w[11:9] == 3'd1 || w[11:9] == 3'd3 || w[11:10] == 2'd2;
      endcase
    end
    if (w_sv) begin
      pd.rag = !w_s[4] && w_s[3:2] != 2'd3;
      pd.ucr = w_s == 5'h12;
      pd.rax = axr(w_s);
    end
    if (w_dv && agu(w_d) && w_sv && (w_s[4:1] == 4'h8 || w_s[4:2] == 3'b111)) pd.rac = 1'b1;
    pd.slw = (w_sv && (w_s[4:2] == 3'b011 || w_s == 5'h13)) || (w_dv && (w_d[4:2] == 3'b011 || w_d == 5'h13));
    pd.prd = w_sv && w_s[4:2] == 3'b101;
    pd.pwr = w_dv && w_d[4:2] == 3'b101;
    if (pd.k == K_OP && ((w_sv && spc(w_s)) || (w_dv && spc(w_d)))) pd.k = K_SPC;
  end

  logic [7:0] x;
  logic       d, b9, fam_m;
  // moves
  logic       mv_s, mv_d;
  logic [4:0] r_s, r_d;
  always_comb begin
    u     = '0;
    is    = I_W;
    u.lg  = L_SUM;
    d     = op[8];
    b9    = op[9];
    x     = op[15:12] == 4'd3 ? {1'b0, op[6:0]} : op[7:0];
    mv_s  = 1'b0;
    mv_d  = 1'b0;
    r_s   = op[4:0];
    r_d   = op[4:0];
    fam_m = 1'b0;
    if (op[15:12] == 4'd0) begin
      u.acd = d;
      if (op[11:8] == 4'd0) begin
        unique case (op[7:5])
          3'd0: begin
            u.s0 = op[4:2] != 0;
            u.a0 = op[1:0];
            u.i0 = op[4] ? op[3:2] : op[1:0];
            u.k0 = op[4] ? S_IX : op[3:2] == 2'd1 ? S_DEC : op[3:2] == 2'd2 ? S_INC : S_SUB;
          end
          3'd2, 3'd3: mv_s = 1'b1;  // loop, bloop: the count
          3'd4: mv_d = 1'b1;
          3'd6: begin mv_d = 1'b1; u.ld0 = 1'b1; u.rn = N_MEM; end
          3'd7: begin mv_s = 1'b1; u.st = 1'b1; end
          default: ;
        endcase
      end else if (op[11:9] == 3'd1) begin
        if (op[7:4] == 4'd1) begin
          u.ilr = 1'b1;
          u.a0  = op[1:0];
          u.i0  = op[1:0];
          u.s0  = op[3:2] != 0;
          u.k0  = op[3:2] == 2'd1 ? S_DEC : op[3:2] == 2'd2 ? S_INC : S_IX;
          u.ear = 1'b1;
          mv_d  = 1'b1;
          r_d   = {4'hF, d};
        end else if (op[8:1] == 8'h65) begin
          u.x  = X_C0;
          u.sa = SA_N;
          u.sh = 1'b1;
          u.ar = op[0];
          u.fw = 1'b1;
          u.fz = 1'b1;
          u.acw = 1'b1;
        end else if (op[3:0] == 4'd0) begin
          u.x  = d ? X_C1 : X_C0;
          u.bh = BH_A;
          unique case (op[7:4])
            4'h0: begin u.acw = 1'b1; u.fw = 1'b1; end
            4'h2: begin u.acw = 1'b1; u.fw = 1'b1; u.fz = 1'b1; u.lg = L_XOR; end
            4'h4: begin u.acw = 1'b1; u.fw = 1'b1; u.fz = 1'b1; u.lg = L_AND; end
            4'h6: begin u.acw = 1'b1; u.fw = 1'b1; u.fz = 1'b1; u.lg = L_OR; end
            4'h8: begin u.yn = 1'b1; u.fw = 1'b1; end
            4'hA: u.lzw = 1'b1;
            4'hC: begin u.lzw = 1'b1; u.lzc = 1'b1; end
            default: ;
          endcase
        end
      end else if (op[11]) begin
        is   = I_B;
        mv_d = 1'b1;
        r_d  = {2'b11, op[10:8]};
      end else begin
        is    = I_B;
        u.x   = d ? X_C1 : X_C0;
        u.bh  = BH_A;
        u.acw = !op[9];
        u.yn  = op[9];
        u.fw  = 1'b1;
      end
    end else if (op[15:12] == 4'd1) begin
      unique casez (op[11:8])
        4'b010?: begin
          u.acd = d;
          u.acw = 1'b1;
          u.x   = d ? X_C1 : X_C0;
          u.sa  = SA_I;
          u.sn  = op[6:0];
          u.sh  = 1'b1;
          u.ar  = op[7];
          u.fw  = 1'b1;
          u.fz  = 1'b1;
        end
        4'h6: u.st = 1'b1;
        4'h7: begin u.agr = 1'b1; u.sr = {2'b00, op[7:5]}; end
        4'b10??: begin
          u.ear = 1'b1;
          u.a0  = op[6:5];
          u.i0  = op[6:5];
          u.s0  = op[8:7] != 0;
          u.k0  = op[8:7] == 2'd1 ? S_DEC : op[8:7] == 2'd2 ? S_INC : S_IX;
          if (op[9]) begin
            u.st = 1'b1;
            mv_s = 1'b1;
          end else begin
            u.ld0 = 1'b1;
            u.rn  = N_MEM;
            mv_d  = 1'b1;
          end
        end
        4'b11??: begin mv_s = 1'b1; mv_d = 1'b1; r_d = op[9:5]; end
        default: ;
      endcase
    end else if (op[15:12] == 4'd2) begin
      if (!op[11]) begin
        u.ld0 = 1'b1;
        u.rn  = N_MEM;
        mv_d  = 1'b1;
        r_d   = {2'b11, op[10:8]};
      end else begin
        u.st = op[10:9] != 2'd1;
        mv_s = 1'b1;
        r_s  = op[10] ? {3'b111, op[9:8]} : {4'b1000, d};
      end
    end else begin
      // the parallel half
      u.a0 = x[1:0];
      u.i0 = x[1:0];
      unique casez (x[7:5])
        3'b000: begin
          if (x[4]) begin
            u.wac = 1'b1;
            u.sr  = {3'b111, x[1:0]};
            u.we  = 1'b1;
            u.dr  = {3'b110, x[3:2]};
          end else begin
            u.s0 = x[3:2] != 0;
            u.k0 = x[3:2] == 2'd1 ? S_DEC : x[3:2] == 2'd2 ? S_INC : S_IX;
          end
        end
        3'b001: begin
          u.ear = 1'b1;
          u.st  = 1'b1;
          u.wac = 1'b1;
          u.sr  = {3'b111, x[4:3]};
          u.s0  = 1'b1;
          u.k0  = x[2] ? S_IX : S_INC;
        end
        3'b01?: begin
          u.ear = 1'b1;
          u.ld0 = 1'b1;
          u.rn  = N_MEM;
          u.s0  = 1'b1;
          u.k0  = x[2] ? S_IX : S_INC;
          mv_d  = 1'b1;
          r_d   = {2'b11, x[5:3]};
        end
        3'b10?: begin
          u.a0  = 2'd0;
          u.i0  = 2'd0;
          u.ear = 1'b1;
          u.ld0 = 1'b1;
          u.lsw = x[1];
          u.st  = 1'b1;
          u.ssw = !x[1];
          u.wac = 1'b1;
          u.sr  = {4'hF, x[0]};
          u.rn  = N_MEM;
          u.xw1 = 1'b1;
          u.xd1 = x[5:4];
          u.s0  = 1'b1;
          u.k0  = x[2] ? S_IX : S_INC;
          u.s1  = 1'b1;
          u.k1  = x[3];
        end
        default: begin
          if (x[1:0] == 2'd3) begin
            u.a0  = {1'b0, x[5]};
            u.i0  = {1'b0, x[5]};
            u.xd1 = {1'b1, x[4]};
            u.xd2 = {1'b0, x[4]};
          end else begin
            u.xd1 = {x[5], 1'b0};
            u.xd2 = {x[4], 1'b1};
          end
          u.ear = 1'b1;
          u.ld0 = 1'b1;
          u.ld1 = 1'b1;
          u.rn  = N_MEM;
          u.xw1 = 1'b1;
          u.xw2 = 1'b1;
          u.s0  = 1'b1;
          u.k0  = x[2] ? S_IX : S_INC;
          u.s1  = 1'b1;
          u.k1  = x[3];
        end
      endcase
      // the main one
      u.acd = d;
      unique case (op[15:12])
        4'd3: begin
          u.acw = 1'b1;
          u.fw  = 1'b1;
          u.fz  = 1'b1;
          u.x   = d ? X_C1 : X_C0;
          u.bh  = BH_X;
          u.bx  = {1'b1, b9};
          unique case ({op[7], op[11:10]})
            3'b000: u.lg = L_XOR;
            3'b001: u.lg = L_AND;
            3'b010: u.lg = L_OR;
            3'b011: begin u.lg = b9 ? L_OR : L_AND; u.y = d ? Y_C0 : Y_C1; end
            3'b100: begin
              u.lg = L_XOR;
              if (b9) begin u.bh = BH_0; u.yn = 1'b1; end
              else u.y = d ? Y_C0 : Y_C1;
            end
            3'b101: begin u.sh = 1'b1; u.sa = SA_X; end
            3'b110: begin u.sh = 1'b1; u.sa = SA_X; u.ar = 1'b1; end
            default: begin u.sh = 1'b1; u.sa = SA_C; u.ar = b9; end
          endcase
        end
        4'd4, 4'd5, 4'd6: begin
          u.acw = 1'b1;
          u.fw  = 1'b1;
          u.x   = op[13] ? X_0 : d ? X_C1 : X_C0;
          u.yn  = op[12];
          if (!op[11]) begin
            u.bh = BH_X;
            u.bx = op[10:9];
          end else if (!op[10]) begin
            u.bh = BH_X;
            u.bl = BL_X;
            u.bx = {1'b1, b9};
          end else if (!b9) u.y = d ? Y_C0 : Y_C1;
          else u.y = Y_P;
        end
        4'd7: begin
          u.acw = 1'b1;
          u.fw  = 1'b1;
          u.x   = d ? X_C1 : X_C0;
          u.bx  = {1'b1, b9};
          unique casez (op[11:9])
            3'b00?: u.bl = BL_X;
            3'b010: u.bh = BH_1;
            3'b011: u.bl = BL_1;
            3'b100: begin u.bh = BH_1; u.yn = 1'b1; end
            3'b101: begin u.bl = BL_1; u.yn = 1'b1; end
            3'b110: begin u.x = X_0; u.y = d ? Y_C1 : Y_C0; u.yn = 1'b1; end
            default: begin u.x = X_0; u.y = Y_P; u.yn = 1'b1; end
          endcase
        end
        4'd8: unique casez (op[11:8])
          4'b?000: ;
          4'b?001: begin u.acd = op[11]; u.acw = 1'b1; u.fw = 1'b1; end
          4'h2: begin u.x = X_C0; u.y = Y_C1; u.yn = 1'b1; u.fw = 1'b1; end
          4'h3: begin u.mul = 1'b1; u.ma = MA_X0H; u.mb = MB_X0H; end
          4'h4: begin u.mul = 1'b1; u.ma = MA_0; end
          4'h5: begin u.y = Y_P; u.fw = 1'b1; end
          4'h6, 4'h7: begin u.bh = BH_X; u.bx = {1'b1, d}; u.fw = 1'b1; end
          4'hA: u.mdw = 3'b001;
          4'hB: begin u.mdw = 3'b001; u.mdv = 1'b1; end
          4'hC: u.mdw = 3'b100;
          4'hD: begin u.mdw = 3'b100; u.mdv = 1'b1; end
          4'hE: u.mdw = 3'b010;
          default: begin u.mdw = 3'b010; u.mdv = 1'b1; end
        endcase
        4'd14: begin
          u.mul = 1'b1;
          u.mac = 1'b1;
          u.msb = op[10];
          u.ma  = op[11] ? (b9 ? MA_C1 : MA_C0) : b9 ? MA_X0H : MA_X0L;
          u.mb  = op[11] ? (d ? MB_X1H : MB_X0H) : d ? MB_X1H : MB_X1L;
        end
        4'd15: begin
          u.x  = d ? X_C1 : X_C0;
          u.ma = d ? MA_X1L : MA_X0L;
          u.mb = d ? MB_X1H : MB_X0H;
          u.bl = BL_R;
          u.bx = {1'b1, b9};
          unique casez (op[11:9])
            3'b000: begin u.sh = 1'b1; u.sn = 7'h10; u.acw = 1'b1; u.fw = 1'b1; u.fz = 1'b1; end
            3'b010: begin u.sh = 1'b1; u.sn = 7'h70; u.acw = 1'b1; u.fw = 1'b1; u.fz = 1'b1; end
            3'b0?1: begin u.mul = 1'b1; u.mac = 1'b1; u.msb = op[10]; end
            3'b10?: begin u.x = X_B; u.y = Y_P; u.bh = BH_X; u.rnd = 1'b1; u.acw = 1'b1; u.fw = 1'b1; end
            3'b110: begin u.rnd = 1'b1; u.acw = 1'b1; u.fw = 1'b1; end
            default: begin u.x = X_B; u.y = Y_P; u.rnd = 1'b1; u.acw = 1'b1; u.fw = 1'b1; end
          endcase
        end
        default: begin
          // 9 .. D
          if (op[10:8] == 3'd1) begin
            u.acd = op[11];
            u.fw  = 1'b1;
            u.fz  = !op[14];
            unique case (op[15:12])
              4'd9: begin u.sh = 1'b1; u.sn = 7'h70; u.ar = 1'b1; u.x = op[11] ? X_C1 : X_C0; u.acw = 1'b1; end
              4'd10: begin u.y = op[11] ? Y_C1 : Y_C0; u.yabs = 1'b1; u.acw = 1'b1; end
              4'd11: u.y = op[11] ? Y_C1 : Y_C0;
              default: begin u.x = op[11] ? X_C1 : X_C0; u.bh = BH_X; u.bx = {1'b1, op[12]}; u.yn = 1'b1; end
            endcase
          end else begin
            fam_m = 1'b1;
            u.mul = 1'b1;
            u.mun = op[13];
            if (op[14]) begin
              u.ma = op[12] ? MA_C1 : MA_C0;
              u.mb = op[11] ? MB_X1H : MB_X0H;
            end else if (op[13]) begin
              u.ma = op[12] ? MA_X0H : MA_X0L;
              u.mb = op[11] ? MB_X1H : MB_X1L;
            end else begin
              u.ma = op[11] ? MA_X1L : MA_X0L;
              u.mb = op[11] ? MB_X1H : MB_X0H;
            end
            u.y   = Y_P;
            u.acw = op[10:9] != 0;
            u.fw  = op[10:9] != 0;
            if (op[10:9] == 2'd1) begin u.x = X_B; u.bl = BL_R; u.rnd = 1'b1; end
            if (op[10:9] == 2'd2) u.x = d ? X_C1 : X_C0;
          end
        end
      endcase
    end
    if (mv_s) begin
      u.sr = r_s;
      if (r_s[4:2] == 3'b110) begin
        u.rn = N_AX;
        u.xs = r_s[1:0];
      end else if (r_s[4:1] == 4'h8 || r_s[4:2] == 3'b111) u.wac = 1'b1;
      else if (r_s[4:2] == 3'b011) is = I_ST;
      else if (r_s == 5'h12) is = I_CR;
      else if (r_s == 5'h13) is = I_SR;
      else if (r_s[4]) is = I_P;
      else u.agr = 1'b1;
    end
    if (mv_d) begin
      u.dr = r_d;
      if (mv_s && u.wac && agu(r_d)) begin
        // the address registers are written in R
        u.wac = 1'b0;
        u.rn  = N_AC;
      end
      if (r_d[4:2] == 3'b110 && !(mv_s && u.wac)) begin
        u.xw1 = 1'b1;
        u.xd1 = r_d[1:0];
      end else if (op[15:5] == 11'h004 && ((!r_d[4] && r_d[3:2] != 2'd3) || r_d == 5'h12)) u.agw = 1'b1;
      else u.we = 1'b1;
    end
  end
endmodule
