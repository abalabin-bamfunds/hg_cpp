cmake_minimum_required(VERSION 3.31)

project(
    hg
    VERSION 0.1.0
    DESCRIPTION "An engine for forward propagation through computation graphs"
    LANGUAGES CXX
)

include(CTest)
include(FetchContent)
include(GNUInstallDirs)

set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# Release artifacts retain symbols for post-build debugging without changing generated optimization.
if(MSVC)
    add_compile_options($<$<CONFIG:Release>:/Zi>)
    add_link_options($<$<CONFIG:Release>:/DEBUG>)
else()
    add_compile_options($<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:CXX>>:-g>)
endif()

option(HG_BUILD_LIBRARY "Build and install the HG standard library" ON)
if(HG_BUILD_LIBRARY AND NOT EMSCRIPTEN)
    if(DEFINED ENV{CONDA_PREFIX})
        list(PREPEND CMAKE_PREFIX_PATH "$ENV{CONDA_PREFIX}")
    endif()
    find_package(ICU REQUIRED COMPONENTS uc i18n)
endif()
set(HG_WASM_ICU_DATA_FILE "" CACHE FILEPATH "Full ICU data package matching the Emscripten ICU port")

option(HG_BUNDLE_FMT "Build and install fmt into the package prefix" OFF)
if(HG_BUNDLE_FMT)
    set(FMT_INSTALL ON CACHE BOOL "Install fmt with HG" FORCE)
    set(_hg_build_shared_libs "${BUILD_SHARED_LIBS}")
    if(EMSCRIPTEN)
        set(BUILD_SHARED_LIBS OFF)
    else()
        set(BUILD_SHARED_LIBS ON)
    endif()
    FetchContent_Declare(
        fmt
        GIT_REPOSITORY https://github.com/fmtlib/fmt.git
        GIT_TAG 12.2.0
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(fmt)
    set(BUILD_SHARED_LIBS "${_hg_build_shared_libs}")
    if(NOT EMSCRIPTEN)
        get_target_property(fmt_type fmt TYPE)
        if(NOT fmt_type STREQUAL "SHARED_LIBRARY")
            message(FATAL_ERROR "HG_BUNDLE_FMT requires fmt to be built as a shared library")
        endif()
    endif()
else()
    find_package(fmt CONFIG REQUIRED)
endif()

# Installed libraries must not retain build-environment dependency paths.
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH FALSE)
if(APPLE)
    set(native_library_install_rpath "@loader_path")
elseif(WIN32)
    set(native_library_install_rpath "")
else()
    set(native_library_install_rpath "$ORIGIN")
endif()

option(HG_BUILD_PYTHON "Build the Python extension module" OFF)
option(HG_BUILD_BENCHMARKS "Build performance benchmarks" OFF)
option(HG_BUILD_WEB "Build the HTTP extension" OFF)
option(HG_BUILD_ADAPTORS "Build application data adaptors" OFF)
option(HG_ENABLE_LTO "Enable interprocedural optimization" OFF)
option(HG_ENABLE_NATIVE_OPTIMIZATIONS "Tune for the build host CPU" OFF)
option(HG_TEST_COMPILE_O1 "Compile test targets with O1 optimization" OFF)

set(HG_PGO_MODE "OFF" CACHE STRING "PGO mode: OFF, GENERATE, or USE")
set_property(CACHE HG_PGO_MODE PROPERTY STRINGS OFF GENERATE USE)
set(HG_PGO_PROFILE_DIR "${PROJECT_BINARY_DIR}/pgo-data" CACHE PATH "GCC PGO profile directory")

include(cmake/BuildOptimizations.cmake)

if(EMSCRIPTEN)
    if(HG_BUILD_PYTHON OR HG_BUILD_BENCHMARKS OR HG_BUILD_WEB OR HG_BUILD_ADAPTORS)
        message(FATAL_ERROR "The Emscripten build supports the HG core and standard library targets only")
    endif()
else()
    find_package(Threads REQUIRED)
    if(BUILD_TESTING AND NOT HG_BUILD_LIBRARY)
        message(FATAL_ERROR "BUILD_TESTING requires HG_BUILD_LIBRARY")
    endif()
    set(QUILL_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(QUILL_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(QUILL_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
endif()

FetchContent_Declare(
    tpack
    GIT_REPOSITORY https://github.com/uentity/tpack.git
    GIT_TAG v0.3.4
    GIT_SHALLOW TRUE
    OVERRIDE_FIND_PACKAGE
)
FetchContent_MakeAvailable(tpack)

FetchContent_Declare(
    ddvisitor
    GIT_REPOSITORY https://github.com/uentity/ddvisitor.git
    GIT_TAG v0.9.6
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(ddvisitor)

if(NOT EMSCRIPTEN)
    FetchContent_Declare(
        quill
        GIT_REPOSITORY https://github.com/odygrd/quill.git
        GIT_TAG v13.1.0
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(quill)
endif()

set(hg_sources
    src/compiled_graph.cpp
    src/context.cpp
    src/evaluation_profile.cpp
    src/evaluation_profiler.cpp
    src/evaluation_profiler_report.cpp
    src/global_state.cpp
    src/graph_instance_id.cpp
    src/graph_argument.cpp
    src/graph_run.cpp
    src/graph_wiring.cpp
    src/dispatch_cast.cpp
    src/dispatch.cpp
    src/dispatch_selector.cpp
    src/graph_wiring_structure.cpp
    src/nested_graph.cpp
    src/nested.cpp
    src/nested_graph_execution.cpp
    src/map_graph_argument.cpp
    src/map_node_definition.cpp
    src/map_entries.cpp
    src/map_node.cpp
    src/map.cpp
    src/reduce_graph_argument.cpp
    src/reduce_node.cpp
    src/reduce_node_definition.cpp
    src/reduce.cpp
    src/mesh_node.cpp
    src/mesh.cpp
    src/switch_node.cpp
    src/switch.cpp
    src/normalized_wiring_arguments.cpp
    src/operator.cpp
    src/operators.cpp
    src/queue.cpp
    src/node/aggregate_node_template_base.cpp
    src/node/node_template.cpp
    src/guarantee_parameter.cpp
    src/runtime_type.cpp
    src/runtime_graph.cpp
    src/node_exception_capture.cpp
    src/try_except.cpp
    src/graph/dynamic_node_subscriber_storage.cpp
    src/scratch_pad.cpp
    src/service.cpp
    src/service_catalogue.cpp
    src/scalar/allocation.cpp
    src/scalar/buffer_operations.cpp
    src/scalar/enum/type.cpp
    src/scalar/format.cpp
    src/scalar/portable_buffer_codec.cpp
    src/scalar/literal_operations.cpp
    src/scalar/inference.cpp
    src/scalar/literal_sentinel.cpp
    src/scalar/allocation_pool.cpp
    src/scalar/bundle/runtime_type.cpp
    src/scalar/dict/type.cpp
    src/scalar/dict/shared_runtime_type.cpp
    src/scalar/string_storage.cpp
    src/scalar/bytes_storage.cpp
    src/scalar/cpp_runtime_type.cpp
    src/scalar/bundle/type.cpp
    src/scalar/list/type.cpp
    src/scalar/set/type.cpp
    src/scalar/set/shared_runtime_type.cpp
    src/scalar/struct/type.cpp
    src/scalar/tuple/runtime_type.cpp
    src/scalar/tuple/type.cpp
    src/scalar/runtime_type.cpp
    src/scalar/type.cpp
    src/signature.cpp
    src/signature_specificity.cpp
    src/realtime_evaluation_engine.cpp
    src/simulation_evaluation_engine.cpp
    src/symbol.cpp
    src/time_series/tsl/tsl_type.cpp
    src/time_series/tsl/tsl_runtime_type.cpp
    src/time_series/tsl/tsl_reference_sample.cpp
    src/time_series/tsl/tsl_reference_representation.cpp
    src/time_series/tsl/wiring.cpp
    src/time_series/tsl/operators.cpp
    src/time_series/fixed/fixed_reference_sample.cpp
    src/time_series/fixed/fixed_reference_representation.cpp
    src/time_series/tsb/tsb_type.cpp
    src/time_series/tsb/tsb_runtime_type.cpp
    src/time_series/tsb/wiring.cpp
    src/time_series/tsb/operators.cpp
    src/time_series/ref/dynamic_reference_input.cpp
    src/time_series/dynamic_value_input.cpp
    src/time_series/ref/fixed_item_selection.cpp
    src/time_series/ref/ref_item_notifications.cpp
    src/time_series/ref/ref_notification.cpp
    src/time_series/ref/ref_input_sample.cpp
    src/time_series/ref/ref_provider.cpp
    src/time_series/ref/ref_runtime_type.cpp
    src/time_series/ref/ref_type.cpp
    src/time_series/ref/ref_node.cpp
    src/time_series/tsd/tsd_type.cpp
    src/time_series/tsd/tsd_key_subscription.cpp
    src/time_series/tsd/tsd_runtime_type.cpp
    src/time_series/tsd/tsd_dereferenced_representation.cpp
    src/time_series/tsd/tsd_item_reference_representation.cpp
    src/time_series/tsd/tsd_reference_representation.cpp
    src/time_series/tsd/tsd_reference_sample.cpp
    src/time_series/tsd/operators.cpp
    src/time_series/tsw/tsw_type.cpp
    src/time_series/tsw/tsw_runtime_type.cpp
    src/time_series/tsw/tsw_reference_sample.cpp
    src/time_series/tss/tss_type.cpp
    src/time_series/tss/tss_runtime_type.cpp
    src/time_series/tss/tss_reference_sample.cpp
    src/time_series/collection_membership.cpp
    src/time_series/output_path.cpp
    src/testing/time_series_tick_comparison.cpp
    src/time_series/time_series_runtime_type.cpp
    src/time_series/literal_operations.cpp
    src/time_series/tick_serializer.cpp
    src/time_series/tick_format.cpp
    src/time_series_type.cpp
    src/time_series_variable.cpp
    src/time_series_value_type.cpp
    src/thread_local_pointer.cpp
    src/type.cpp
    src/type/schema.cpp
    src/type/schema_metadata.cpp
    src/type/type_registration.cpp
    src/type_of.cpp
    src/type_registry.cpp
    src/variadic_wiring_record.cpp
    src/variable.cpp
    src/variable_registry.cpp
    src/version.cpp
    src/wiring_context.cpp
    src/wiring_error.cpp
    src/wiring_materialisation.cpp
    src/wiring_record.cpp
    src/wired_output.cpp
    src/wiring_template.cpp
)
if(EMSCRIPTEN)
    list(APPEND hg_sources src/logging_disabled.cpp)
else()
    list(APPEND hg_sources src/logging.cpp)
endif()

if(EMSCRIPTEN)
    add_library(hg STATIC ${hg_sources})
else()
    add_library(hg SHARED ${hg_sources})
endif()
add_library(hg::hg ALIAS hg)

target_compile_features(hg PUBLIC cxx_std_23)
target_compile_options(hg PUBLIC $<$<CXX_COMPILER_ID:MSVC>:/bigobj>)
target_compile_definitions(hg PRIVATE HG_BUILDING_ENGINE HG_VERSION="${PROJECT_VERSION}")
if(EMSCRIPTEN)
    target_link_libraries(hg PUBLIC ddv::ddvisitor fmt::fmt-header-only)
    target_compile_options(hg PUBLIC -fwasm-exceptions)
    target_link_options(hg INTERFACE -fwasm-exceptions)
else()
    target_compile_definitions(hg PRIVATE QUILL_DLL_EXPORT)
    target_link_libraries(hg PUBLIC ddv::ddvisitor fmt::fmt PRIVATE quill::quill Threads::Threads)
endif()
target_include_directories(
    hg
    PUBLIC
        $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

set_target_properties(
    hg
    PROPERTIES
        CXX_EXTENSIONS OFF
        WINDOWS_EXPORT_ALL_SYMBOLS ON
        INSTALL_RPATH "${native_library_install_rpath}"
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR}
)

if(HG_BUILD_LIBRARY)
    set(hg_library_sources
        src/library/logical.cpp
        src/library/numeric.cpp
        src/library/temporal.cpp
        src/library/conversion.cpp
        src/library/copy_with.cpp
        src/library/tick_serialization.cpp
        src/library/protocol_framing.cpp
        src/library/protocol.cpp
        src/library/remote_service.cpp
        src/library/remote_service_discovery.cpp
        src/library/remote_transports.cpp
        src/library/in_process_transport.cpp
        src/library/in_process_transport_graph.cpp
        src/library/collect.cpp
        src/library/emit.cpp
        src/library/operators.cpp
        src/library/graph_utilities.cpp
        src/library/range.cpp
        src/library/filter_by.cpp
        src/library/collection.cpp
        src/library/tss.cpp
        src/library/tsd_transform.cpp
        src/library/string.cpp
        src/library/string_regex.cpp
        src/library/string_collection.cpp
        src/library/string_format.cpp
        src/library/stream.cpp
        src/library/buffering.cpp
        src/library/merge.cpp
        src/library/analytical.cpp
        src/library/random.cpp
        src/library/timed.cpp
        src/library/window.cpp
        src/library/running.cpp
        src/library/collection_reduction.cpp
        src/library/log.cpp
    )

    if(EMSCRIPTEN)
        get_filename_component(_emscripten_root "${CMAKE_CXX_COMPILER}" DIRECTORY)
        set(_emscripten_icu_port "${_emscripten_root}/tools/ports/icu.py")
        if(NOT EXISTS "${_emscripten_icu_port}")
            message(FATAL_ERROR "Could not locate the Emscripten ICU port at ${_emscripten_icu_port}")
        endif()
        file(READ "${_emscripten_icu_port}" _emscripten_icu_port_source)
        string(REGEX MATCH "VERSION = '([0-9]+)_[0-9]+'" _emscripten_icu_version_match
               "${_emscripten_icu_port_source}")
        if(NOT _emscripten_icu_version_match)
            message(FATAL_ERROR "Could not read the ICU version from ${_emscripten_icu_port}")
        endif()
        set(_emscripten_icu_major "${CMAKE_MATCH_1}")
        set(_emscripten_icu_data_name "icudt${_emscripten_icu_major}l.dat")
        if(NOT HG_WASM_ICU_DATA_FILE)
            execute_process(
                COMMAND "${_emscripten_root}/em-config" CACHE
                RESULT_VARIABLE _em_config_result
                OUTPUT_VARIABLE _em_cache_dir
                OUTPUT_STRIP_TRAILING_WHITESPACE
            )
            if(_em_config_result EQUAL 0)
                set(_emscripten_icu_cache_data
                    "${_em_cache_dir}/ports/icu/icu/source/data/in/${_emscripten_icu_data_name}")
                if(EXISTS "${_emscripten_icu_cache_data}")
                    set(HG_WASM_ICU_DATA_FILE "${_emscripten_icu_cache_data}" CACHE FILEPATH
                        "Full ICU data package matching the Emscripten ICU port" FORCE)
                endif()
            endif()
        endif()
        if(NOT EXISTS "${HG_WASM_ICU_DATA_FILE}")
            message(FATAL_ERROR
                "HG_BUILD_LIBRARY with Emscripten requires the matching full ICU data file "
                "${_emscripten_icu_data_name}. Set HG_WASM_ICU_DATA_FILE to that file."
            )
        endif()
        get_filename_component(_icu_data_name "${HG_WASM_ICU_DATA_FILE}" NAME)
        if(NOT _icu_data_name STREQUAL _emscripten_icu_data_name)
            message(FATAL_ERROR
                "HG_WASM_ICU_DATA_FILE must be ${_emscripten_icu_data_name} for the "
                "Emscripten ICU port, got ${_icu_data_name}"
            )
        endif()
        file(TO_CMAKE_PATH "${HG_WASM_ICU_DATA_FILE}" ICU_DATA_FILE_ASM_PATH)
        string(REPLACE "\\" "\\\\" ICU_DATA_FILE_ASM_PATH "${ICU_DATA_FILE_ASM_PATH}")
        string(REPLACE "\"" "\\\"" ICU_DATA_FILE_ASM_PATH "${ICU_DATA_FILE_ASM_PATH}")
        set(ICU_DATA_ASM_SYMBOL "icudt${_emscripten_icu_major}_dat")
        configure_file(cmake/icu_data.S.in "${CMAKE_CURRENT_BINARY_DIR}/icu_data.S" @ONLY)
        set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/icu_data.S" PROPERTIES
            OBJECT_DEPENDS "${HG_WASM_ICU_DATA_FILE}")
        enable_language(ASM)
        add_library(hg_wasm_icu_data STATIC "${CMAKE_CURRENT_BINARY_DIR}/icu_data.S")
        add_library(hg::wasm_icu_data ALIAS hg_wasm_icu_data)
        set_target_properties(hg_wasm_icu_data PROPERTIES EXPORT_NAME wasm_icu_data)
    endif()

    if(EMSCRIPTEN)
        add_library(hg_library STATIC ${hg_library_sources})
    else()
        add_library(hg_library SHARED ${hg_library_sources})
    endif()
    add_library(hg::library ALIAS hg_library)

    target_compile_features(hg_library PUBLIC cxx_std_23)
    target_compile_definitions(hg_library PRIVATE HG_BUILDING_LIBRARY)
    if(EMSCRIPTEN)
        target_compile_options(hg_library PRIVATE --use-port=icu)
        target_link_options(hg_library INTERFACE -Wl,--undefined=hg_library_registration_anchor
                             -Wl,--export=hg_library_registration_anchor)
        target_link_libraries(hg_library PUBLIC hg::hg hg::wasm_icu_data fmt::fmt-header-only)
        target_link_options(hg_library INTERFACE --use-port=icu)
        set_property(TARGET hg_library APPEND PROPERTY INTERFACE_LINK_LIBRARIES_DIRECT hg::hg)
    else()
        target_link_libraries(hg_library PUBLIC hg::hg PRIVATE ICU::uc ICU::i18n fmt::fmt)
    endif()
    target_include_directories(
        hg_library
        PUBLIC
            $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    )

    set_target_properties(
        hg_library
        PROPERTIES
            CXX_EXTENSIONS OFF
            EXPORT_NAME library
            INSTALL_RPATH "${native_library_install_rpath}"
            VERSION ${PROJECT_VERSION}
            SOVERSION ${PROJECT_VERSION_MAJOR}
    )
endif()

if(BUILD_TESTING AND NOT EMSCRIPTEN)
    add_subdirectory(tests)
endif()

if(HG_BUILD_PYTHON)
    add_subdirectory(bindings/python)
endif()

if(HG_BUILD_WEB)
    add_subdirectory(extensions/web)
endif()

if(HG_BUILD_ADAPTORS)
    add_subdirectory(extensions/adaptors)
endif()

if(HG_BUILD_BENCHMARKS)
    add_subdirectory(benchmarks)
endif()

include(CMakePackageConfigHelpers)

configure_package_config_file(
    cmake/hgConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/hgConfig.cmake"
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/hg"
)

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/hgConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

if(HG_BUILD_LIBRARY)
    set(hg_install_targets hg hg_library)
else()
    set(hg_install_targets hg)
endif()
install(
    TARGETS ${hg_install_targets}
    EXPORT hgTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
)
if(EMSCRIPTEN AND HG_BUILD_LIBRARY)
    install(TARGETS hg_wasm_icu_data EXPORT hgTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
endif()

install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

install(
    EXPORT hgTargets
    FILE hgTargets.cmake
    NAMESPACE hg::
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/hg"
)

install(
    FILES
        "${CMAKE_CURRENT_BINARY_DIR}/hgConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/hgConfigVersion.cmake"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/hg"
)
