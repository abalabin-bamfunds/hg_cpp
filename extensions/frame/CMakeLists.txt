cmake_minimum_required(VERSION 3.31)

project(hg_frame LANGUAGES CXX)

include(CTest)
include(GNUInstallDirs)

option(HG_FRAME_BUILD_ARROW "Build the optional Arrow adapter" OFF)
option(HG_FRAME_BUILD_BENCHMARKS "Build optional frame benchmarks" OFF)
option(HG_FRAME_BUILD_PYTHON "Build the optional Python frame module" OFF)

if(HG_FRAME_BUILD_PYTHON AND NOT TARGET hg::python)
    find_package(hg CONFIG REQUIRED COMPONENTS python)
elseif(NOT TARGET hg::hg)
    find_package(hg CONFIG REQUIRED)
endif()

if(EMSCRIPTEN)
    set(frame_library_type STATIC)
else()
    set(frame_library_type SHARED)
endif()

add_library(
    hg_frame ${frame_library_type}
    src/aggregation_count.cpp
    src/aggregation_statistics.cpp
    src/aggregation_sum.cpp
    src/arithmetic.cpp
    src/column.cpp
    src/column_expression.cpp
    src/comparison.cpp
    src/conversion.cpp
    src/expression.cpp
    src/frame.cpp
    src/frame_output.cpp
    src/snapshot_conversion.cpp
    src/combine.cpp
    src/schema_storage.cpp
    src/group_by.cpp
    src/pivot.cpp
    src/join.cpp
    src/join_definition.cpp
    src/join_multi.cpp
    src/join_matcher.cpp
    src/join_results.cpp
    src/join_runtime.cpp
    src/literal.cpp
    src/logical.cpp
    src/operators.cpp
    src/reduction.cpp
    src/reference_sample.cpp
    src/tick_capture.cpp
    src/tick_reader.cpp
    src/queue_operations.cpp
    src/with_columns.cpp
    src/collection.cpp
    src/format.cpp
)
add_library(hg::frame ALIAS hg_frame)

target_compile_features(hg_frame PUBLIC cxx_std_23)
target_link_libraries(hg_frame PUBLIC hg::hg hg::library)
if(EMSCRIPTEN)
    target_link_options(hg_frame INTERFACE -Wl,--undefined=hg_frame_registration_anchor
                         -Wl,--export=hg_frame_registration_anchor)
    # Frame overload registrations require library operator globals before frame operator globals.
    set_property(TARGET hg_frame APPEND PROPERTY INTERFACE_LINK_LIBRARIES_DIRECT hg::library)
endif()
target_compile_definitions(hg_frame PRIVATE HG_FRAME_BUILDING_LIBRARY)
if(APPLE)
    set(frame_library_install_rpath "@loader_path")
elseif(WIN32)
    set(frame_library_install_rpath "")
else()
    set(frame_library_install_rpath "$ORIGIN")
endif()
set_target_properties(
    hg_frame
    PROPERTIES
        CXX_EXTENSIONS OFF
        INSTALL_RPATH "${frame_library_install_rpath}"
        INSTALL_RPATH_USE_LINK_PATH FALSE
)
if(WIN32)
    set_target_properties(hg_frame PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
endif()
target_include_directories(
    hg_frame
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

install(
    TARGETS hg_frame
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
)
install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(HG_FRAME_BUILD_ARROW)
    find_package(Arrow CONFIG REQUIRED)
    if(NOT TARGET Arrow::arrow_shared)
        message(FATAL_ERROR "The Arrow package must provide Arrow::arrow_shared")
    endif()

    add_library(hg_frame_arrow SHARED src/arrow.cpp src/arrow_ipc.cpp)
    add_library(hg::frame_arrow ALIAS hg_frame_arrow)
    target_compile_features(hg_frame_arrow PUBLIC cxx_std_23)
    target_link_libraries(hg_frame_arrow PUBLIC hg::frame Arrow::arrow_shared)
    target_include_directories(hg_frame_arrow PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
    set_target_properties(
        hg_frame_arrow
        PROPERTIES
            CXX_EXTENSIONS OFF
            INSTALL_RPATH "${frame_library_install_rpath}"
            INSTALL_RPATH_USE_LINK_PATH FALSE
            WINDOWS_EXPORT_ALL_SYMBOLS ON
    )
    install(
        TARGETS hg_frame_arrow
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
        INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
    )

endif()

if(HG_FRAME_BUILD_PYTHON)
    find_package(Python 3.12 COMPONENTS Interpreter Development.Module Development.SABIModule REQUIRED)
    nanobind_add_module(_hg_frame STABLE_ABI NB_SHARED python/src/python.cpp)
    target_compile_features(_hg_frame PRIVATE cxx_std_23)
    target_link_libraries(_hg_frame PRIVATE hg::python hg::frame)
    if(HG_FRAME_BUILD_ARROW)
        target_link_libraries(_hg_frame PRIVATE hg_frame_arrow)
        target_compile_definitions(_hg_frame PRIVATE HG_FRAME_PYTHON_ARROW)
    endif()

    set(frame_python_package_dir "${CMAKE_CURRENT_BINARY_DIR}/python/hg_frame")
    file(MAKE_DIRECTORY "${frame_python_package_dir}")
    configure_file(python/hg_frame/__init__.py "${frame_python_package_dir}/__init__.py" COPYONLY)
    if(APPLE)
        set(frame_python_build_rpath "@loader_path/../..;@loader_path/../../hg")
        set(frame_python_install_rpath "@loader_path/../${CMAKE_INSTALL_LIBDIR}")
    elseif(WIN32)
        set(frame_python_build_rpath "")
        set(frame_python_install_rpath "")
    else()
        set(frame_python_build_rpath "$ORIGIN/../..;$ORIGIN/../../hg")
        set(frame_python_install_rpath "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
    endif()
    set_target_properties(
        _hg_frame
        PROPERTIES
            LIBRARY_OUTPUT_DIRECTORY "${frame_python_package_dir}"
            RUNTIME_OUTPUT_DIRECTORY "${frame_python_package_dir}"
            BUILD_RPATH "${frame_python_build_rpath}"
            INSTALL_RPATH "${frame_python_install_rpath}"
            INSTALL_RPATH_USE_LINK_PATH FALSE
    )

    if(WIN32)
        add_custom_command(
            TARGET _hg_frame POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    $<TARGET_RUNTIME_DLLS:_hg_frame> "$<TARGET_FILE_DIR:_hg_frame>"
            COMMAND_EXPAND_LISTS
            VERBATIM
        )
    endif()

    install(TARGETS _hg_frame LIBRARY DESTINATION hg_frame RUNTIME DESTINATION hg_frame)
    install(FILES python/hg_frame/__init__.py DESTINATION hg_frame)
    if(WIN32)
        install(FILES $<TARGET_RUNTIME_DLLS:_hg_frame> DESTINATION hg_frame)
    endif()

    if(BUILD_TESTING)
        set(frame_python_import_environment
            "PYTHONPATH=path_list_prepend:${CMAKE_CURRENT_BINARY_DIR}/python"
        )
        if(TARGET hg_python)
            get_target_property(hg_python_binary_dir hg_python BINARY_DIR)
            list(APPEND frame_python_import_environment "PYTHONPATH=path_list_prepend:${hg_python_binary_dir}")
        elseif(DEFINED hg_DIR)
            get_filename_component(frame_hg_prefix "${hg_DIR}/../../.." ABSOLUTE)
            list(APPEND frame_python_import_environment "PYTHONPATH=path_list_prepend:${frame_hg_prefix}")
        endif()

        foreach(import_order IN ITEMS frame_first hg_first)
            if(import_order STREQUAL "frame_first")
                set(imports "import hg_frame; import hgraph")
            else()
                set(imports "import hgraph; import hg_frame")
            endif()

            add_test(
                NAME hg_frame_python_import_${import_order}
                COMMAND "${Python_EXECUTABLE}" -c "${imports}"
            )
            set_tests_properties(
                hg_frame_python_import_${import_order}
                PROPERTIES ENVIRONMENT_MODIFICATION "${frame_python_import_environment}"
            )
        endforeach()

        add_test(
            NAME hg_frame_python_schema_declarations
            COMMAND "${Python_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/python/tests/schema_declarations.py"
        )
        set_tests_properties(
            hg_frame_python_schema_declarations
            PROPERTIES ENVIRONMENT_MODIFICATION "${frame_python_import_environment}"
        )

        add_test(
            NAME hg_frame_python_operator_conversions
            COMMAND "${Python_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/python/tests/operator_conversions.py"
        )
        set_tests_properties(
            hg_frame_python_operator_conversions
            PROPERTIES ENVIRONMENT_MODIFICATION
                "${frame_python_import_environment};HG_PYTHON_FRAME_TYPE=set:native"
        )

        if(HG_FRAME_BUILD_ARROW)
            add_test(
                NAME hg_frame_python_conversions
                COMMAND "${Python_EXECUTABLE}" -m pytest -q "${CMAKE_CURRENT_SOURCE_DIR}/python/tests/conversions.py"
            )
            set_tests_properties(
                hg_frame_python_conversions
                PROPERTIES ENVIRONMENT_MODIFICATION
                    "${frame_python_import_environment};HG_PYTHON_FRAME_TYPE=set:arrow"
            )
        else()
            add_test(
                NAME hg_frame_python_native_only
                COMMAND "${Python_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/python/tests/native_only.py"
            )
            set_tests_properties(
                hg_frame_python_native_only
                PROPERTIES ENVIRONMENT_MODIFICATION
                    "${frame_python_import_environment};HG_PYTHON_FRAME_TYPE=set:native"
            )
        endif()
    endif()
endif()

if(HG_FRAME_BUILD_BENCHMARKS)
    add_executable(hg_frame_expression_benchmark benchmarks/expression_benchmark.cpp)
    target_link_libraries(hg_frame_expression_benchmark PRIVATE hg::frame)

    add_executable(hg_frame_incremental_sum_benchmark benchmarks/incremental_sum_benchmark.cpp)
    target_link_libraries(hg_frame_incremental_sum_benchmark PRIVATE hg::frame)

    add_executable(hg_frame_group_by_benchmark benchmarks/group_by_benchmark.cpp)
    target_link_libraries(hg_frame_group_by_benchmark PRIVATE hg::frame)

    if(HG_FRAME_BUILD_ARROW)
        find_package(ArrowCompute CONFIG REQUIRED)
        find_package(ArrowAcero CONFIG REQUIRED)
        add_executable(hg_frame_group_by_arrow_benchmark benchmarks/group_by_benchmark.cpp)
        target_compile_definitions(hg_frame_group_by_arrow_benchmark PRIVATE HG_FRAME_GROUP_BY_ARROW_BENCHMARK)
        target_link_libraries(hg_frame_group_by_arrow_benchmark PRIVATE hg::frame_arrow
                                                                       ArrowCompute::arrow_compute_shared
                                                                       ArrowAcero::arrow_acero_shared)

        add_executable(hg_frame_arrow_benchmark benchmarks/arrow_benchmark.cpp)
        target_link_libraries(hg_frame_arrow_benchmark PRIVATE hg::frame_arrow ArrowCompute::arrow_compute_shared)
        add_executable(hg_frame_arrow_ipc_benchmark benchmarks/arrow_ipc_benchmark.cpp)
        target_link_libraries(hg_frame_arrow_ipc_benchmark PRIVATE hg::frame_arrow)
        add_executable(hg_frame_compaction_benchmark benchmarks/compaction_benchmark.cpp)
        target_link_libraries(hg_frame_compaction_benchmark PRIVATE hg::frame_arrow
                                                                    ArrowCompute::arrow_compute_shared)
    endif()
endif()

if(BUILD_TESTING)
    add_executable(hg_frame_column_test tests/column_test.cpp)
    target_link_libraries(hg_frame_column_test PRIVATE hg::frame)
    add_test(NAME hg_frame_column_test COMMAND hg_frame_column_test)

    add_executable(hg_frame_provider_integration_test tests/provider_integration_test.cpp)
    target_link_libraries(hg_frame_provider_integration_test PRIVATE hg::frame)
    add_test(NAME hg_frame_provider_integration_test COMMAND hg_frame_provider_integration_test)

    add_executable(hg_frame_tsc_test tests/tsc_test.cpp)
    target_link_libraries(hg_frame_tsc_test PRIVATE hg::frame)
    add_test(NAME hg_frame_tsc_test COMMAND hg_frame_tsc_test)

    add_executable(hg_frame_frame_test tests/frame_test.cpp)
    target_link_libraries(hg_frame_frame_test PRIVATE hg::frame)
    add_test(NAME hg_frame_frame_test COMMAND hg_frame_frame_test)

    add_executable(hg_frame_expression_test tests/expression_test.cpp)
    target_link_libraries(hg_frame_expression_test PRIVATE hg::frame)
    add_test(NAME hg_frame_expression_test COMMAND hg_frame_expression_test)

    find_package(Catch2 3 CONFIG REQUIRED)
    add_executable(hg_frame_schema_storage_test tests/schema_storage_test.cpp)
    target_link_libraries(hg_frame_schema_storage_test PRIVATE hg::frame Catch2::Catch2WithMain)
    add_test(NAME hg_frame_schema_storage_test COMMAND hg_frame_schema_storage_test)
    add_executable(hg_frame_batch_storage_test tests/batch_storage_test.cpp)
    target_link_libraries(hg_frame_batch_storage_test PRIVATE hg::frame Catch2::Catch2WithMain)
    add_test(NAME hg_frame_batch_storage_test COMMAND hg_frame_batch_storage_test)

    add_executable(hg_frame_with_columns_binding_test tests/with_columns_binding_test.cpp)
    target_link_libraries(hg_frame_with_columns_binding_test PRIVATE hg::frame Catch2::Catch2WithMain)
    add_test(NAME hg_frame_with_columns_binding_test COMMAND hg_frame_with_columns_binding_test)

    add_executable(hg_frame_reduction_test tests/reduction_test.cpp)
    target_link_libraries(hg_frame_reduction_test PRIVATE hg::frame Catch2::Catch2WithMain)
    add_test(NAME hg_frame_reduction_test COMMAND hg_frame_reduction_test)

    add_executable(hg_frame_with_columns_test tests/with_columns_test.cpp)
    target_link_libraries(hg_frame_with_columns_test PRIVATE hg::frame Catch2::Catch2WithMain)
    add_test(NAME hg_frame_with_columns_test COMMAND hg_frame_with_columns_test)

    add_executable(hg_frame_pivot_test tests/pivot_test.cpp)
    target_link_libraries(hg_frame_pivot_test PRIVATE hg::frame Catch2::Catch2WithMain)
    add_test(NAME hg_frame_pivot_test COMMAND hg_frame_pivot_test)

    add_executable(hg_frame_grouped_literal_test tests/grouped_literal_test.cpp)
    target_link_libraries(hg_frame_grouped_literal_test PRIVATE hg::frame Catch2::Catch2WithMain)
    add_test(NAME hg_frame_grouped_literal_test COMMAND hg_frame_grouped_literal_test)

    add_executable(hg_frame_group_by_test tests/group_by_test.cpp)
    target_link_libraries(hg_frame_group_by_test PRIVATE hg::frame Catch2::Catch2WithMain)
    add_test(NAME hg_frame_group_by_test COMMAND hg_frame_group_by_test)

    add_executable(hg_frame_join_test tests/join_test.cpp tests/join_publication_test.cpp tests/join_input_test.cpp
                                     tests/join_definition_test.cpp tests/join_wiring_test.cpp tests/join_multi_test.cpp
                                     tests/join_matcher_test.cpp tests/join_results_test.cpp tests/join_runtime_test.cpp)
    target_link_libraries(hg_frame_join_test PRIVATE hg::frame Catch2::Catch2WithMain)
    target_include_directories(hg_frame_join_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_test(NAME hg_frame_join_test COMMAND hg_frame_join_test)

    add_executable(hg_frame_collection_test tests/collection_test.cpp)
    target_link_libraries(hg_frame_collection_test PRIVATE hg::frame Catch2::Catch2WithMain)
    add_test(NAME hg_frame_collection_test COMMAND hg_frame_collection_test)

    add_executable(hg_frame_conversion_test tests/conversion_test.cpp)
    target_link_libraries(hg_frame_conversion_test PRIVATE hg::frame Catch2::Catch2WithMain)
    add_test(NAME hg_frame_conversion_test COMMAND hg_frame_conversion_test)

    add_executable(hg_frame_copy_test tests/copy_test.cpp)
    target_link_libraries(hg_frame_copy_test PRIVATE hg::frame Catch2::Catch2WithMain)
    add_test(NAME hg_frame_copy_test COMMAND hg_frame_copy_test)

    add_executable(hg_frame_snapshot_conversion_test tests/snapshot_conversion_test.cpp)
    target_link_libraries(hg_frame_snapshot_conversion_test PRIVATE hg::frame Catch2::Catch2WithMain)
    add_test(NAME hg_frame_snapshot_conversion_test COMMAND hg_frame_snapshot_conversion_test)

    add_executable(hg_frame_combine_test tests/combine_test.cpp)
    target_link_libraries(hg_frame_combine_test PRIVATE hg::frame Catch2::Catch2WithMain)
    add_test(NAME hg_frame_combine_test COMMAND hg_frame_combine_test)

    add_executable(hg_frame_reference_sample_test tests/reference_sample_test.cpp)
    target_link_libraries(hg_frame_reference_sample_test PRIVATE hg::frame Catch2::Catch2WithMain)
    add_test(NAME hg_frame_reference_sample_test COMMAND hg_frame_reference_sample_test)

    add_executable(hg_frame_queue_test tests/queue_test.cpp)
    target_link_libraries(hg_frame_queue_test PRIVATE hg::frame Catch2::Catch2WithMain)
    add_test(NAME hg_frame_queue_test COMMAND hg_frame_queue_test)

    add_executable(hg_frame_format_test tests/format_test.cpp)
    target_link_libraries(hg_frame_format_test PRIVATE hg::frame Catch2::Catch2WithMain)
    add_test(NAME hg_frame_format_test COMMAND hg_frame_format_test)

    add_executable(hg_frame_tick_serialization_test tests/tick_serialization_test.cpp)
    target_link_libraries(hg_frame_tick_serialization_test PRIVATE hg::frame Catch2::Catch2WithMain)
    add_test(NAME hg_frame_tick_serialization_test COMMAND hg_frame_tick_serialization_test)

    if(HG_FRAME_BUILD_ARROW)
        add_executable(hg_frame_arrow_test tests/arrow_test.cpp)
        target_link_libraries(hg_frame_arrow_test PRIVATE hg::frame_arrow)
        add_test(NAME hg_frame_arrow_test COMMAND hg_frame_arrow_test)

        add_executable(hg_frame_arrow_ipc_test tests/arrow_ipc_test.cpp)
        target_link_libraries(hg_frame_arrow_ipc_test PRIVATE hg::frame_arrow)
        add_test(NAME hg_frame_arrow_ipc_test COMMAND hg_frame_arrow_ipc_test)
    endif()
endif()
