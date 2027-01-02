#the version of the aot code generator (docs/dynarec/AOT-FILE.md 1.1) : the sha-256 of the sources its code depends on , the same in the
#pc's build that makes a file and in the board's that runs it
#cmake -DSRC=nullgc/src -DOUT=aot_version.cpp [-DLIST=file] -P aot_version.cmake , at every build . LIST : what it is made from
#
#gc/aot , gc/jit and gc/gx/xf : each source is in one of these lists , a new one that isn't stops the build . in doubt it goes in : too much costs
#a new file for each game , too little a wrong one
#(a script has no policies of its own : if(.. IN_LIST ..) is an error w/ a cmake 3 otherwise)
cmake_minimum_required(VERSION 3.16)
set(AOT_IN
	aot.h aot_a32.cpp aot_a32_dec.cpp aot_a32_dec.h aot_access.cpp aot_ahead.cpp aot_alloc.cpp aot_alloc.h aot_alloc_valid.cpp aot_bits.cpp aot_build.cpp aot_ccall.cpp aot_cfg.cpp aot_cfn.def
	aot_again.cpp aot_charge.cpp aot_comb.cpp aot_conv.cpp aot_conv.h aot_cost.cpp aot_early.cpp aot_enter.cpp aot_enter_valid.cpp aot_find.cpp
	aot_flow.cpp aot_flow.h aot_fp.cpp aot_ftemp.cpp aot_frame.cpp aot_gqr.cpp aot_hle.cpp aot_hle.h aot_hp.cpp aot_hsave.cpp aot_hsave.h aot_idiom.cpp aot_inl.cpp aot_inline.cpp
	aot_ir.cpp aot_jit.cpp aot_known.cpp aot_lanes.cpp aot_late.cpp aot_late.h aot_lean.cpp aot_link.cpp aot_load.cpp aot_main.cpp aot_nat.cpp aot_nat.h aot_note.cpp aot_opt.cpp aot_opt.h
	aot_order.cpp aot_out.cpp aot_pairs.cpp aot_pipe.cpp aot_promote.cpp aot_rcp.cpp aot_regs.cpp aot_regs.h aot_run.h aot_share.cpp aot_share.h aot_side.cpp aot_sink.cpp
	aot_sum.cpp aot_unit.cpp aot_unswitch.cpp aot_var.cpp aot_way.cpp)
#(the running side , what only prints or names , who only looks at finished code)
set(AOT_OUT
	aot_again_valid.cpp aot_a32_chk.h aot_a32_exec.cpp aot_a32_expr.cpp aot_a32_image.cpp aot_a32_rows.cpp
	aot_a32_same.cpp aot_a32_valid.cpp aot_a32_valid.h aot_a32_way.cpp aot_elf.cpp aot_file.cpp aot_file.h aot_patch.cpp aot_patch.h aot_rep.cpp aot_run.cpp aot_sha.cpp aot_sha.h aot_watch.cpp)
set(JIT_IN
	a32.h a32_emit.cpp a32_emit.h a32_emit_fp.cpp a32_emit_map.cpp a32_emit_mem.cpp a32_enc.cpp a32_enc.def a32_enc.h a32_opt_mem.cpp
	a32_regs.h a32_sel.cpp a32_sel.h a32_sel_fp.cpp a32_sel_mem.cpp cbuf.h cpu_irint.cpp cpu_irint.h cse.cpp dse.cpp hreg.cpp hreg.h
	idle.cpp idle.h irint.cpp irint.h jit.cpp jit.h jit_hint.cpp jit_hint.h lift.cpp lift.h lift_brls.cpp lift_brls.h lift_fp.cpp
	lift_int.cpp lift_int.h nir.cpp nir.h nir_eff.cpp nir_ops.inc nir_parse.cpp nir_print.cpp nir_slot.cpp nir_valid.cpp ops_a32.def
	ops_a32_access.def ops_a32_ccall.def ops_a32_fp.def ops_a32_frame.def ops_a32_hle.def ops_a32_late.def ops_a32_mem.def ops_a32_pipe.def
	ops_a32_share.def ops_brls.cpp ops_brls.def ops_core.def ops_fp.cpp ops_fp.def ops_h.def ops_hle.def ops_hsave.def ops_int.cpp
	ops_int.def ops_access.def ops_late.def ops_pipe.def ops_share.def ops_x64.def pass.cpp pass.h passes.cpp passes.h pins.cpp pins.h ra.cpp ra.h
	ra_valid.cpp region.cpp region.h rt.h rt_a32.cpp ssa.cpp ssa.h
	a32_vec.cpp a32_vec.h nir_vec.cpp nir_vec.h ops_a32_vec.def)
set(JIT_OUT
	cpu_jit.cpp cpu_jit.h jit_dis.cpp jit_prof.cpp jit_prof.h lockstep.cpp lockstep.h rt_blk.cpp rt_call.cpp rt_fault.cpp
	rt_tcb.cpp rt_x64.cpp x64.h x64_emit.cpp x64_enc.cpp x64_enc.def x64_enc.h x64_regs.h x64_sel.cpp)
#the vertex kernels in the file (docs/dynarec/AOT-FILE.md 1.5) : who makes them , what a key's fields stand for and what is in the constants
#(xc_one.h x1_key x1_fill , from what xc_sel.h and xf.cpp decode) , today's kernels , whose bits they have to have
set(XF_IN
	xk.h xk_back.cpp xk_file.cpp xk_gen.cpp xk_gen.h xk_make.cpp xk_name.cpp xk_poll.h xk_sched.cpp xk_sched.h
	xc.h xc_lit.h xc_one.h xc_pos.h xc_rd.h xc_sel.h xc_tg.h xf.cpp xf.h xf_fp.h)
#(the table , the check , who only reads what a kernel leaves , the other ways to transform)
set(XF_OUT
	xk_eval.cpp xk_run.cpp xc_clip.h xc_list.h xc_rec.h xc_tri.h xf_dir.h xf_fast.cpp xf_int.h xf_lu.cpp xf_lu.h xf_neon.h xf_prim.cpp)

set(files)
foreach(d aot jit gx/xf)
	get_filename_component(D ${d} NAME)
	string(TOUPPER ${D} D)
	file(GLOB l RELATIVE ${SRC}/gc/${d} ${SRC}/gc/${d}/*.cpp ${SRC}/gc/${d}/*.h ${SRC}/gc/${d}/*.def ${SRC}/gc/${d}/*.inc)
	foreach(f ${l})
		if(f IN_LIST ${D}_IN)
			list(APPEND files gc/${d}/${f})
		elseif(NOT f IN_LIST ${D}_OUT)
			message(FATAL_ERROR "cmake/aot_version.cmake : src/gc/${d}/${f} is in none of its lists : does the aot's code depend on it ?")
		endif()
	endforeach()
endforeach()
#the interpreter's side (the guest's cycles , decoding , C functions)
file(GLOB l RELATIVE ${SRC} ${SRC}/gc/gekko/*.cpp ${SRC}/gc/gekko/*.h ${SRC}/gc/gekko/*.def ${SRC}/gc/gekko/*.inc)
list(APPEND files ${l})
#the context , how far a run of pipe writes may go , the fifo's registers (rt_a32_gpb has their bits) , what is ram , the packed
#vertex , an attribute's op , the formats' numbers : with all they include
set(todo gc/gc_context.h gc/mem/gpipe.h gc/cp/cp.h gc/pi/pi.h gc/mem/mem.h gc/gx/setup/compact.h gc/gx/vtx/vtx.h gc/gx/gx_regs.h)
while(todo)
	list(GET todo 0 f)
	list(REMOVE_AT todo 0)
	if(f IN_LIST files AND NOT f MATCHES "gc_context.h|gpipe.h")
		continue()
	endif()
	list(APPEND files ${f})
	file(STRINGS ${SRC}/${f} l REGEX "^[ \t]*#[ \t]*include[ \t]+\"")
	get_filename_component(d ${f} DIRECTORY)
	foreach(i ${l})
		string(REGEX REPLACE "^[^\"]*\"([^\"]*)\".*" "\\1" i "${i}")
		foreach(p "${d}/${i}" "${i}")
			#(a header beside it , ..)
			get_filename_component(p "/${p}" ABSOLUTE)
			string(REGEX REPLACE "^/+" "" p ${p})
			if(EXISTS ${SRC}/${p})
				if(NOT p IN_LIST files)
					list(APPEND todo ${p})
				endif()
				break()
			endif()
		endforeach()
	endforeach()
endwhile()
list(REMOVE_DUPLICATES files)
list(SORT files)

#path , a space , sha256 , lf . a cr before a lf doesn't count (a checkout on another system)
set(t "")
foreach(f ${files})
	file(READ ${SRC}/${f} x)
	string(REPLACE "\r\n" "\n" x "${x}")
	string(SHA256 h "${x}")
	string(APPEND t "${f} ${h}\n")
endforeach()
string(SHA256 v "${t}")
if(LIST)
	file(WRITE ${LIST} "${t}")
endif()
set(o "//made by cmake/aot_version.cmake , do not edit\nextern const char aot_version_hex[];\nconst char aot_version_hex[] = \"${v}\";\n")
set(was "")
if(EXISTS ${OUT})
	file(READ ${OUT} was)
endif()
if(NOT was STREQUAL o)
	file(WRITE ${OUT} "${o}")
endif()
