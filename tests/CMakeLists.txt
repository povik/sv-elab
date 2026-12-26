if (WITH_COVERAGE)
    if (CMAKE_CXX_COMPILER_ID STREQUAL Clang)
        set(test_launcher
            ${CMAKE_COMMAND} -E env
            LLVM_PROFILE_FILE=${CMAKE_BINARY_DIR}/yosys-slang.%p.profraw
        )

        add_custom_target(
            coverage
            COMMAND
                llvm-profdata merge -sparse
                yosys-slang.*.profraw
                -o yosys-slang.profdata
            COMMAND
                llvm-cov export -format lcov
                $<TARGET_FILE:yosys-slang>
                -instr-profile=yosys-slang.profdata
                --ignore-filename-regex=/third_party/
                --ignore-filename-regex=^/usr
                > yosys-slang.info
            WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        )
    endif()
endif()

set(ALL_TESTS
    unit/async.ys
    unit/dff.ys
    unit/dualedge.ys
    unit/function_call.ys
    unit/expression_attrs.ys
    unit/latch.ys
    unit/latch_addressing.ys
    unit/perf_unrolled_writes.ys
    unit/selftests.tcl
    various/assign_mixing.ys
    various/assignment_pattern_lhs.ys
    various/bb_detect.ys
    various/blackbox_scenarios.ys
    various/bus_range.ys
    various/concurrent_assert.ys
    various/defaults.ys
    various/delays.ys
    various/dualedge.ys
    various/expr.ys
    various/flop_naming.ys
    various/forever_diag.ys
    various/fork_join.ys
    various/formal_define.ys
    various/formal_stmts.ys
    various/hierref_error.ys
    various/huge_reg.ys
    various/ignore_asserts.ys
    various/init.ys
    various/intf_array_naming.ys
    various/intf_w_hierarchy.ys
    various/issue112.ys
    various/issue127.ys
    various/issue142.ys
    various/issue143.ys
    various/issue208.ys
    various/issue227.ys
    various/issue240.ys
    various/issue266.ys
    various/issue300.ys
    various/issue354.ys
    various/issue372.ys
    various/issue376.ys
    various/issue395.ys
    various/issue400.ys
    various/issue50.ys
    various/keep_hierarchy_attr.ys
    various/mem_inference.ys
    various/meminit.ys
    various/meminit_partial.ys
    various/mux_src.ys
    various/net_type_diag.ys
    various/pragmas.ys
    various/readmem.ys
    various/readmem_diag.ys
    various/recursion_diag.ys
    various/regress.ys
    various/specify.ys
    various/stringattrs.ys
    various/stringparams.ys
    various/timescale.ys
    various/tranif.ys
    various/top_attr.ys
    various/unimplemented.ys
    various/unknown_cells.ys
    various/toplevel_intf.ys
    various/wait_test.ys
    various/expect_test.ys
    various/program_test.ys
    various/synthesis_define.ys
)

foreach(test_script ${ALL_TESTS})
    set(test_fullpath ${CMAKE_CURRENT_SOURCE_DIR}/${test_script})
    get_filename_component(test_dir ${test_fullpath} DIRECTORY)
    add_test(
        NAME ${test_script}
        WORKING_DIRECTORY ${test_dir}
        COMMAND
            ${test_launcher}
            ${YOSYS_BINDIR}/yosys -m $<TARGET_FILE:yosys-slang> ${test_fullpath}
    )
endforeach()

set_tests_properties(unit/perf_unrolled_writes.ys PROPERTIES TIMEOUT 60)
