if(HG_ENABLE_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT hg_ipo_supported OUTPUT hg_ipo_error LANGUAGES CXX)
    if(NOT hg_ipo_supported)
        message(FATAL_ERROR "HG_ENABLE_LTO is not supported by this toolchain: ${hg_ipo_error}")
    endif()

    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION TRUE)

    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
        include(CheckCXXCompilerFlag)
        set(hg_gcc_lto_compile_options
            -flto=auto
            -flto-partition=balanced
            -fdevirtualize-at-ltrans
        )
        list(APPEND hg_gcc_lto_compile_options -fno-semantic-interposition -fno-plt)

        foreach(hg_flag IN LISTS hg_gcc_lto_compile_options)
            string(MAKE_C_IDENTIFIER "${hg_flag}" hg_flag_id)
            check_cxx_compiler_flag("${hg_flag}" "HG_HAS_${hg_flag_id}")
            if(NOT HG_HAS_${hg_flag_id})
                message(FATAL_ERROR "HG_ENABLE_LTO requires GCC support for ${hg_flag}")
            endif()
        endforeach()

        add_compile_options(${hg_gcc_lto_compile_options})
        add_link_options(-flto=auto -flto-partition=balanced)

        include(CheckLinkerFlag)
        check_linker_flag(CXX "-Wl,-O2" HG_HAS_GNU_LINKER_O2)
        if(NOT HG_HAS_GNU_LINKER_O2)
            message(FATAL_ERROR "HG_ENABLE_LTO requires linker support for -Wl,-O2")
        endif()
        add_link_options(-Wl,-O2)
    endif()
endif()

if(HG_ENABLE_NATIVE_OPTIMIZATIONS)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$" OR MSVC)
        message(FATAL_ERROR "HG_ENABLE_NATIVE_OPTIMIZATIONS requires GCC or Clang")
    endif()

    include(CheckCXXCompilerFlag)
    foreach(hg_flag IN ITEMS -march=native -mtune=native)
        string(MAKE_C_IDENTIFIER "${hg_flag}" hg_flag_id)
        check_cxx_compiler_flag("${hg_flag}" "HG_HAS_${hg_flag_id}")
        if(NOT HG_HAS_${hg_flag_id})
            message(FATAL_ERROR "HG_ENABLE_NATIVE_OPTIMIZATIONS requires compiler support for ${hg_flag}")
        endif()
    endforeach()
    add_compile_options(-march=native -mtune=native)
endif()

string(TOUPPER "${HG_PGO_MODE}" hg_pgo_mode)
if(NOT hg_pgo_mode MATCHES "^(OFF|GENERATE|USE)$")
    message(FATAL_ERROR "HG_PGO_MODE must be OFF, GENERATE, or USE; got '${HG_PGO_MODE}'")
endif()

if(NOT hg_pgo_mode STREQUAL "OFF")
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        message(FATAL_ERROR "HG_PGO_MODE=${hg_pgo_mode} is supported only with GCC")
    endif()

    include(CheckCXXCompilerFlag)
    get_filename_component(hg_pgo_profile_dir "${HG_PGO_PROFILE_DIR}" ABSOLUTE BASE_DIR "${PROJECT_BINARY_DIR}")
    check_cxx_compiler_flag(
        "-fprofile-prefix-path=${PROJECT_BINARY_DIR}"
        HG_HAS_GCC_PROFILE_PREFIX_PATH
    )
    if(NOT HG_HAS_GCC_PROFILE_PREFIX_PATH)
        message(FATAL_ERROR "HG_PGO_MODE=${hg_pgo_mode} requires GCC support for -fprofile-prefix-path")
    endif()

    set(hg_pgo_profiled_target
        "$<IN_LIST:$<TARGET_PROPERTY:TYPE>,EXECUTABLE;SHARED_LIBRARY;MODULE_LIBRARY>"
    )
    if(hg_pgo_mode STREQUAL "GENERATE")
        add_compile_options(
            "$<${hg_pgo_profiled_target}:-fprofile-prefix-path=${PROJECT_BINARY_DIR}>"
            "$<${hg_pgo_profiled_target}:-fprofile-generate=${hg_pgo_profile_dir}>"
            "$<${hg_pgo_profiled_target}:-fprofile-update=atomic>"
        )
        add_link_options("$<${hg_pgo_profiled_target}:-fprofile-generate=${hg_pgo_profile_dir}>")
    else()
        file(GLOB_RECURSE hg_pgo_profiles LIST_DIRECTORIES false "${hg_pgo_profile_dir}/*.gcda")
        if(NOT hg_pgo_profiles)
            message(FATAL_ERROR
                "HG_PGO_MODE=USE requires GCC .gcda profiles in ${hg_pgo_profile_dir}. "
                "Train with: python tools/pgo.py train --target <target> -- <workload command>"
            )
        endif()

        foreach(hg_flag IN ITEMS -Werror=missing-profile -Werror=coverage-mismatch)
            string(MAKE_C_IDENTIFIER "${hg_flag}" hg_flag_id)
            check_cxx_compiler_flag("${hg_flag}" "HG_HAS_${hg_flag_id}")
            if(NOT HG_HAS_${hg_flag_id})
                message(FATAL_ERROR "HG_PGO_MODE=USE requires GCC support for ${hg_flag}")
            endif()
        endforeach()

        add_compile_options(
            "$<${hg_pgo_profiled_target}:-fprofile-prefix-path=${PROJECT_BINARY_DIR}>"
            "$<${hg_pgo_profiled_target}:-fprofile-use=${hg_pgo_profile_dir}>"
            "$<${hg_pgo_profiled_target}:-fprofile-correction>"
            "$<${hg_pgo_profiled_target}:-Werror=missing-profile>"
            "$<${hg_pgo_profiled_target}:-Werror=coverage-mismatch>"
        )
        add_link_options(
            "$<${hg_pgo_profiled_target}:-fprofile-use=${hg_pgo_profile_dir}>"
            "$<${hg_pgo_profiled_target}:-fprofile-correction>"
        )
    endif()
endif()
