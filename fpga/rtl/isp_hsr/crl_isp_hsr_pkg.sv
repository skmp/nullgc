// crl_isp_hsr_pkg: the types shared by the isp_hsr parts (docs/fpga/RTL.md 6.2). A block in the depth pipeline:
// the block stream's fields (RTL.md 4.3; the tile apart, crl_isp_hsr's t_cur), the prim's ISP word decoded, and the tag buffer place the fill stage chose
// for its prim (buffer, batch index, fresh / joined).
package crl_isp_hsr_pkg;
  // the ISP word's bits (GV_ISP_*, src/gc/gx/sw/sw_gold_fmt.h)
  localparam int I_ZFUNC = 1, I_ZUPD = 4, I_ISPZ = 5, I_Z16 = 6, I_LINES = 7, I_FMT = 9, I_BATCH = 12,
                 I_NOSHADE = 13, I_PEZ = 14, I_EARLY = 17;

  typedef struct packed {
    logic [5:0]  prim;
    logic [1:0]  slot;
    logic [3:0]  r;
    logic [2:0]  bx;
    logic [7:0]  m;
    logic        first, last;
    logic        ispz, zupd, early;
    logic [2:0]  zf;
    logic [1:0]  on;   // LINES: the field mask, bit py
    logic        tc;   // tag class: not NOSHADE (batch or ordered), writes the tag buffer
    logic        ord;  // ordered (not BATCH)
    logic        pez;
    logic        fr;   // fresh: its own buffer (ordered, or a batch prim that opens a batch)
    logic        tgt;  // tag buffer
    logic [4:0]  b;    // batch index (0 for fresh)
    logic [26:0] key;  // batch key {FMT, WMASK}
  } blk_t;
endpackage
