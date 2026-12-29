include_guard(GLOBAL)

function(rts_add_native_pose_wide target)
    rts_native_target_architecture_is_amd64(_amd64 _reason)
    if(NOT _amd64 OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        return()
    endif()
    # Build the same isolated leaf in the game and the WWMath fixture.
    # Keep the CPUID and OS-state checks in the baseline target, including
    # under PGO, and prohibit contraction of the ordered pose operations.
    set(_kernel "${CMAKE_SOURCE_DIR}/Core/Libraries/Source/WWVegas/WW3D2/NativePoseWideAVX2.cpp")
    target_sources(${target} PRIVATE "${_kernel}")
    set_source_files_properties("${_kernel}" PROPERTIES
        SKIP_PRECOMPILE_HEADERS ON SKIP_UNITY_BUILD_INCLUSION ON
        COMPILE_OPTIONS "/arch:AVX2;/GL-;/fp:strict")
    target_compile_definitions(${target} PRIVATE RTS_HAS_POSE_WIDE=1)
endfunction()
