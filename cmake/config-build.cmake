# Do we want to build extra SDK stuff or just the game binary?
option(RTS_BUILD_CORE_TOOLS "Build core tools" ON)
option(RTS_BUILD_CORE_EXTRAS "Build core extra tools/tests" OFF)
option(RTS_BUILD_PRODUCT "Build at least one game product target" ON)
option(RTS_BUILD_ZEROHOUR "Build Zero Hour code." ON)
option(RTS_BUILD_GENERALS "Build Generals code." ON)
option(RTS_BUILD_OPTION_PROFILE "Build code with the \"Profile\" configuration." OFF)
option(RTS_BUILD_OPTION_PROFILE_TRACY "Build code with Tracy profiling enabled." OFF)
option(RTS_BUILD_OPTION_DEBUG "Build code with the \"Debug\" configuration." OFF)
option(RTS_BUILD_OPTION_ASAN "Build code with Address Sanitizer." OFF)
option(RTS_BUILD_OPTION_LTCG "Optimize native MSVC Release games at link time." OFF)
if(RTS_BUILD_OPTION_LTCG)
    if(NOT WIN32 OR NOT RTS_BUILD_PRODUCT OR
            NOT CMAKE_C_COMPILER_ID STREQUAL "MSVC" OR
            NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" OR MSVC_VERSION LESS 1930 OR
            RTS_BUILD_OPTION_DEBUG OR RTS_BUILD_OPTION_PROFILE OR
            RTS_BUILD_OPTION_PROFILE_TRACY OR RTS_BUILD_OPTION_ASAN)
        message(FATAL_ERROR "Game LTCG requires a native MSVC 2022 or newer Release product")
    endif()
    rts_require_native_amd64_target("Game LTCG")
    # MSVC /O2 already selects /Ob2. Avoid a D9025 warning on each optimized
    # source when CMake spells out this redundant default before /Ob3.
    foreach(lang IN ITEMS C CXX)
        string(REPLACE "/O2 /Ob2 " "/O2 " CMAKE_${lang}_FLAGS_RELEASE
            "${CMAKE_${lang}_FLAGS_RELEASE}")
    endforeach()
endif()
option(RTS_BUILD_OPTION_VC6_FULL_DEBUG "Build VC6 with full debug info." OFF)
option(RTS_BUILD_OPTION_FFMPEG "Enable FFmpeg support" OFF)
option(RTS_BUILD_STAGE5_PROMOTED_MULTIPLAYER_AUTHORITY
    "Embed reviewed lockstep-v2 Stage 5 authority in an x64 Release product build"
    OFF)

set(RTS_LOCKSTEP_V2_PRODUCT_PROMOTED_KERNEL_MASK 0)
if(RTS_BUILD_STAGE5_PROMOTED_MULTIPLAYER_AUTHORITY)
    if(NOT WIN32 OR IS_VS6_BUILD OR NOT RTS_BUILD_PRODUCT)
        message(FATAL_ERROR
            "Stage 5 multiplayer promotion requires a native Windows product build")
    endif()
    if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
        message(FATAL_ERROR
            "Stage 5 multiplayer promotion requires a native x64 product build")
    endif()
    if(RTS_BUILD_OPTION_DEBUG OR RTS_BUILD_OPTION_PROFILE OR
            RTS_BUILD_OPTION_PROFILE_TRACY OR RTS_BUILD_OPTION_ASAN)
        message(FATAL_ERROR
            "Stage 5 multiplayer promotion is available only to the normal Release product")
    endif()
    # Six kernels completed the separate installed lockstep-v2 qualification:
    # physics, status, collision, AI planning, immutable spatial, and path.
    set(RTS_LOCKSTEP_V2_PRODUCT_PROMOTED_KERNEL_MASK 63)
endif()

# A VC6 product install must be rooted in a task-owned disposable subtree.
# Presets provide the build-local default; an explicitly approved scratch root
# may be supplied by an isolated packaging job.
set(RTS_TASK_OWNED_INSTALL_ROOT "" CACHE PATH
    "Disposable root required for VC6 product installs")
set(RTS_APPROVED_SCRATCH_ROOT "" CACHE PATH
    "Explicitly approved scratch root for VC6 product installs")

if(RTS_BUILD_PRODUCT AND NOT RTS_BUILD_ZEROHOUR AND NOT RTS_BUILD_GENERALS)
    set(RTS_BUILD_ZEROHOUR TRUE)
    message("You must select one project to build, building Zero Hour by default.")
endif()

add_feature_info(CoreTools RTS_BUILD_CORE_TOOLS "Build Core Mod Tools")
add_feature_info(CoreExtras RTS_BUILD_CORE_EXTRAS "Build Core Extra Tools/Tests")
add_feature_info(ZeroHourStuff RTS_BUILD_ZEROHOUR "Build Zero Hour code")
add_feature_info(GeneralsStuff RTS_BUILD_GENERALS "Build Generals code")
add_feature_info(ProfileBuild RTS_BUILD_OPTION_PROFILE "Building as a \"Profile\" build")
add_feature_info(DebugBuild RTS_BUILD_OPTION_DEBUG "Building as a \"Debug\" build")
add_feature_info(AddressSanitizer RTS_BUILD_OPTION_ASAN "Building with address sanitizer")
add_feature_info(Vc6FullDebug RTS_BUILD_OPTION_VC6_FULL_DEBUG "Building VC6 with full debug info")
add_feature_info(GameLTCG RTS_BUILD_OPTION_LTCG "Link-time optimization for native Release games")
add_feature_info(FFmpegSupport RTS_BUILD_OPTION_FFMPEG "Building with FFmpeg support")
add_feature_info(Stage5PromotedMultiplayerAuthority
    RTS_BUILD_STAGE5_PROMOTED_MULTIPLAYER_AUTHORITY
    "Embedding post-gate Stage 5 multiplayer authority")

set(RTS_BUILD_OUTPUT_SUFFIX "" CACHE STRING "Suffix appended to output names of installable targets")

include(${CMAKE_CURRENT_LIST_DIR}/task-owned-install-prefix.cmake)

if(RTS_BUILD_ZEROHOUR)
    cmake_dependent_option(RTS_BUILD_ZEROHOUR_PRODUCT
        "Build the Zero Hour game executable"
        ON "RTS_BUILD_PRODUCT" OFF)
    option(RTS_BUILD_ZEROHOUR_TOOLS "Build tools for Zero Hour" ON)
    option(RTS_BUILD_ZEROHOUR_EXTRAS "Build extra tools/tests for Zero Hour" OFF)
    option(RTS_BUILD_ZEROHOUR_DOCS "Build documentation for Zero Hour" OFF)

    add_feature_info(ZeroHourProduct RTS_BUILD_ZEROHOUR_PRODUCT "Build the Zero Hour game executable")
    add_feature_info(ZeroHourTools RTS_BUILD_ZEROHOUR_TOOLS "Build Zero Hour Mod Tools")
    add_feature_info(ZeroHourExtras RTS_BUILD_ZEROHOUR_EXTRAS "Build Zero Hour Extra Tools/Tests")
    add_feature_info(ZeroHourDocs RTS_BUILD_ZEROHOUR_DOCS "Build Zero Hour Documentation")
endif()

if(RTS_BUILD_GENERALS)
    cmake_dependent_option(RTS_BUILD_GENERALS_PRODUCT
        "Build the Generals game executable"
        ON "RTS_BUILD_PRODUCT" OFF)
    option(RTS_BUILD_GENERALS_TOOLS "Build tools for Generals" ON)
    option(RTS_BUILD_GENERALS_EXTRAS "Build extra tools/tests for Generals" OFF)
    option(RTS_BUILD_GENERALS_DOCS "Build documentation for Generals" OFF)

    add_feature_info(GeneralsProduct RTS_BUILD_GENERALS_PRODUCT "Build the Generals game executable")
    add_feature_info(GeneralsTools RTS_BUILD_GENERALS_TOOLS "Build Generals Mod Tools")
    add_feature_info(GeneralsExtras RTS_BUILD_GENERALS_EXTRAS "Build Generals Extra Tools/Tests")
    add_feature_info(GeneralsDocs RTS_BUILD_GENERALS_DOCS "Build Generals Documentation")
endif()

if(NOT IS_VS6_BUILD)
    # Because we set CMAKE_CXX_STANDARD_REQUIRED and CMAKE_CXX_EXTENSIONS in the compilers.cmake this should be enforced.
    target_compile_features(core_config INTERFACE cxx_std_20)
endif()

if(IS_VS6_BUILD AND RTS_BUILD_OPTION_VC6_FULL_DEBUG)
    target_compile_options(core_config INTERFACE ${RTS_FLAGS} /Zi)
else()
    target_compile_options(core_config INTERFACE ${RTS_FLAGS})
endif()

# This disables a lot of warnings steering developers to use windows only functions/function names.
if(MSVC)
    target_compile_definitions(core_config INTERFACE _CRT_NONSTDC_NO_WARNINGS _CRT_SECURE_NO_WARNINGS $<$<CONFIG:DEBUG>:_DEBUG_CRT>)

    # Pointer truncation is always a correctness defect in native x64 code.
    # Keep the legacy 32-bit/VC6 oracle unchanged while making modern x64
    # targets fail at compile time if one is reintroduced.
    if(CMAKE_SIZEOF_VOID_P EQUAL 8)
        target_compile_options(core_x64_portability_config INTERFACE /we4302 /we4311 /we4312)
    endif()
endif()

if(UNIX)
    target_compile_definitions(core_config INTERFACE _UNIX)
endif()

if(RTS_BUILD_OPTION_DEBUG)
    target_compile_definitions(core_config INTERFACE RTS_DEBUG WWDEBUG DEBUG)
else()
    target_compile_definitions(core_config INTERFACE RTS_RELEASE NDEBUG)
endif()

if(RTS_BUILD_OPTION_PROFILE)
    if(CMAKE_SIZEOF_VOID_P EQUAL 4)
        target_compile_definitions(core_config INTERFACE RTS_PROFILE_LEGACY)
        message(STATUS "Legacy function-entry profiling enabled for 32-bit profile build")
    else()
        message(STATUS "Legacy function-entry profiling disabled for ${CMAKE_SIZEOF_VOID_P}-byte pointer profile build; enable RTS_BUILD_OPTION_PROFILE_TRACY for portable tracing")
    endif()
endif()

# Define a dummy Tracy target when the build option is disabled.
if(RTS_BUILD_OPTION_PROFILE_TRACY)
    include(cmake/tracy.cmake)
else()
    add_library(core_profile_tracy INTERFACE)
endif()

# The generator expression also keeps an accidentally selected Debug
# configuration from inheriting authority from a Release-configured build tree.
target_compile_definitions(core_config INTERFACE
    "$<$<CONFIG:Release>:RTS_LOCKSTEP_V2_PRODUCT_PROMOTED_KERNEL_MASK=${RTS_LOCKSTEP_V2_PRODUCT_PROMOTED_KERNEL_MASK}>")
