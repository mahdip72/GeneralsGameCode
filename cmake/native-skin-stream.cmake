include_guard(GLOBAL)

function(rts_add_native_skin_stream target consumer)
    rts_native_target_architecture_is_amd64(_amd64 _reason)
    if(NOT _amd64 OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        return()
    endif()
    # Only this leaf object may emit AVX2. No PCH, unity or cross-object
    # inlining into the caller that checks CPUID and OS register support.
    set(_kernel "${CMAKE_SOURCE_DIR}/Core/Libraries/Source/WWVegas/WW3D2/NativeSkinStreamAVX2.cpp")
    target_sources(${target} PRIVATE "${_kernel}")
    set_source_files_properties("${_kernel}" PROPERTIES
        SKIP_PRECOMPILE_HEADERS ON SKIP_UNITY_BUILD_INCLUSION ON
        COMPILE_OPTIONS "/arch:AVX2;/GL-;/fp:strict")
    set_property(SOURCE "${consumer}" APPEND PROPERTY COMPILE_DEFINITIONS RTS_HAS_SKIN_STREAM=1)
endfunction()
