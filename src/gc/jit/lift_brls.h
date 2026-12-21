#pragma once
//branch / cr / spr / load-store lifters (owner : lift_brls module) . lift_brls_reg puts them in the lifter table , the
//M ops are rows in ops_brls.def , evals in ops_brls.cpp , tests in tests/jit_brls_test.cpp
//branches : b bc bclr bcctr (ctr decrement , lk on both paths , the bcctr decrement form -> interp) . the in region
//targets are l_taken_blk / l_fall_blk (never w/ lk) , else an exit (EK_FIXED/CALL/COND/RET/IND/INDCALL) from its own
//BF_EXIT block . bclr / bcctr targets are read in the taken block (the old lr , lk writes lr after)
//cr : crand .. crorc (crlog truth tables) , mcrf mfcr mtcrf mcrxr
//spr : mfspr/mtspr of lr ctr xer (slots) , gqr reads (slots) , the plain storage sprs (ldspr/stspr) , tb/dec reads
//(rdtime , exact cycle mid block) , mftb , mfmsr . supervisor ones in user mode (mtag MT_PR) , block ending mtspr and
//the ones w/ side effects (hid0 hid2 wpar dmal thrm ..) go to interp
//system : isync eieio dcbt dcbtst (nothing) , sync dcbst dcbf (nothing , interp w/ two views : gmem_cm_fn) , dcbi
//(the same , interp in user mode too) , tlbie tlbsync (nothing , interp in user mode) ,
//icbi (the hook) ; sc rfi mtmsr mtsr mfsr eciwx ecowx lswx stswx dcbz_l : interp
//loads / stores : d / x / update forms , sign extended , byte reversed (ld* st* , ram w/ negative addressing , else
//the slow path) . a constant ea outside ram (lis base) calls the slow path directly (mmio_r* / mmio_w*) or appends to
//the gather pipe (gp_w*) . lmw stmw (al4 check unless aligned) , lswi stswi (bytes) , lwarx stwcx. , dcbz : the
//trapping ones l_sync first
#include "lift.h"
