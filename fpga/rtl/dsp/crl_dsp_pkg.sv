// crl_dsp_pkg: the audio DSP core's types (docs/fpga/DSP.md). uop_t: what decode tells the stages of an instruction
// (A addresses, R memory data and operands, E arithmetic and writes), pd_t: what fetch tells decode a clock before.
package crl_dsp_pkg;
  // instructions the sequencer handles itself
  typedef enum logic [3:0] {
    K_OP, K_IF, K_J, K_CALL, K_RET, K_RTI, K_JR, K_CALLR, K_LOOPI, K_LOOP, K_BLOOPI, K_BLOOP, K_HALT, K_ILRR, K_SB, K_SPC
  } kind_t;

  typedef struct packed {
    kind_t k;
    logic  two;   // two words
    logic  cc;    // looks at the flags
    logic  agu;   // an address is in ar[ga], or ar3 too
    logic  ag3;
    logic [1:0] ga;
    logic  uwr;   // uses wr, ix, cr, in D
    logic  uix;
    logic  ucr;
    logic  rag;   // rn is ar, ix or wr
    logic  slw;   // a move of a stack or sr
    logic  prd;   // .. from the product
    logic  pwr;   // .. to it
    logic  rac;   // reads ac in R (multiplier, shift count)
    logic  rax;   // reads ax in R
  } pd_t;

  // steps of an address register: + 1, - 1, + ix, - ix
  typedef enum logic [1:0] { S_INC, S_DEC, S_IX, S_SUB } step_t;
  // sources of the immediate
  typedef enum logic [2:0] { I_W, I_B, I_ST, I_SR, I_CR, I_P } imm_t;
  // rn, the 16 bits R hands on: the A stage's value (immediate, address registers), an ax half, memory, an accumulator's part
  typedef enum logic [1:0] { N_A, N_AX, N_MEM, N_AC } rn_t;
  typedef enum logic [1:0] { BH_0, BH_A, BH_X, BH_1 } bh_t;
  typedef enum logic [1:0] { BL_0, BL_X, BL_1, BL_R } bl_t;
  typedef enum logic [2:0] { MA_X0L, MA_X0H, MA_X1L, MA_C0, MA_C1, MA_0, MA_M2, MA_W } ma_t;
  typedef enum logic [1:0] { MB_X0H, MB_X1L, MB_X1H, MB_M2 } mb_t;
  typedef enum logic [1:0] { X_0, X_B, X_C0, X_C1 } x_t;
  typedef enum logic [1:0] { Y_B, Y_P, Y_C0, Y_C1 } y_t;
  typedef enum logic [1:0] { L_AND, L_OR, L_XOR, L_SUM } lg_t;
  typedef enum logic [1:0] { SA_I, SA_X, SA_C, SA_N } sa_t;

  typedef struct packed {
    // A
    logic        s0;    // steps ar[a0]
    step_t       k0;
    logic [1:0]  a0;
    logic [1:0]  i0;    // by ix[i0]
    logic        s1;    // steps ar3
    logic        k1;    // by ix3, else + 1
    logic        ear;   // the address is ar[a0]
    logic        ld0;
    logic        ld1;   // the second load, at ar3
    logic        lsw;   // the load is at ar3
    logic        st;
    logic        ssw;   // the store is at ar3
    logic        agw;   // the immediate to register dr
    logic        agr;   // rn is register sr
    logic        ilr;   // reads instruction memory at ar[a0]
    // R
    rn_t         rn;
    logic [1:0]  xs;    // the ax half rn reads
    logic        xw1;   // ax half xd1 = rn
    logic [1:0]  xd1;
    logic        xw2;   // ax half xd2 = the second load
    logic [1:0]  xd2;
    bh_t         bh;
    bl_t         bl;
    logic [1:0]  bx;    // b's ax half
    ma_t         ma;
    mb_t         mb;
    logic        mun;   // SU counts
    sa_t         sa;    // shift count
    logic [6:0]  sn;
    logic [2:0]  mdw;   // mode bits written: SU, SXM, AM
    logic        mdv;
    // E
    x_t          x;
    y_t          y;
    logic        yn;    // - y
    logic        yabs;  // - y when it is negative
    logic        rnd;
    lg_t         lg;
    logic        sh;    // the shifter's result
    logic        ar;    // arithmetic
    logic        fw;    // flags
    logic        fz;    // c and o are 0
    logic        lzw;
    logic        lzc;
    logic        acw;   // ac[acd] = the result
    logic        acd;
    logic        mul;   // a product
    logic        mac;   // added to the last
    logic        msb;   // subtracted
    logic        pexp;  // the product as its four registers
    // moves
    logic        wac;   // w is of an accumulator: part sr
    logic        we;    // w to register dr, in E
    logic [4:0]  sr;
    logic [4:0]  dr;
  } uop_t;
endpackage
