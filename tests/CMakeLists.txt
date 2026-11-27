find_package(Catch2 3 QUIET)
if(NOT Catch2_FOUND)
    include(FetchContent)
    FetchContent_Declare(
        Catch2
        GIT_REPOSITORY https://github.com/catchorg/Catch2.git
        GIT_TAG v3.11.0
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(Catch2)
    target_compile_features(Catch2 PUBLIC cxx_std_23)
    list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)
endif()
include(Catch)

add_library(test_shared_schema_provider SHARED type/test_shared_schema_provider.cpp)
target_link_libraries(test_shared_schema_provider PRIVATE hg::hg)
target_include_directories(test_shared_schema_provider PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/type")
set_target_properties(test_shared_schema_provider PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)

add_library(test_shared_declarations_provider SHARED type/test_shared_declarations_provider.cpp)
target_link_libraries(test_shared_declarations_provider PRIVATE hg::hg)
set_target_properties(test_shared_declarations_provider PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
# Hidden visibility gives the provider its own declaration statics, so lookup must find the canonical descriptor.
# macOS consumers use default visibility, as hg::python requires there.
if(NOT APPLE)
    set_target_properties(test_shared_declarations_provider PROPERTIES CXX_VISIBILITY_PRESET hidden
                                                                     VISIBILITY_INLINES_HIDDEN ON)
endif()

add_executable(hg_declaration_identity_tests type/declaration_identity_test.cpp)
target_link_libraries(hg_declaration_identity_tests PRIVATE hg::library Catch2::Catch2WithMain
                                                          test_shared_declarations_provider)
add_test(NAME hg_declaration_identity_tests COMMAND hg_declaration_identity_tests)

# Keep the global allocation override isolated while testing scalar literal construction and cleanup.
add_executable(hg_scalar_literal_tests value/scalar/scalar_literal_test.cpp value/scalar/test_scalar_provider.cpp)
target_include_directories(hg_scalar_literal_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(hg_scalar_literal_tests PRIVATE hg::hg Catch2::Catch2WithMain)
catch_discover_tests(hg_scalar_literal_tests DISCOVERY_MODE PRE_TEST TEST_PREFIX "scalar_literal::")

add_executable(hg_scalar_runtime_registry_tests
    value/scalar/runtime_type_registry_test.cpp
    value/scalar/test_scalar_provider.cpp)
target_include_directories(hg_scalar_runtime_registry_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/value/scalar")
target_link_libraries(hg_scalar_runtime_registry_tests PRIVATE hg::hg Catch2::Catch2WithMain)
catch_discover_tests(hg_scalar_runtime_registry_tests DISCOVERY_MODE PRE_TEST
                     TEST_PREFIX "scalar_runtime_registry::")

add_executable(hg_scalar_type_dispatch_tests
    value/scalar/scalar_dispatch_before_type_of.cpp
    value/scalar/scalar_type_dispatch_test.cpp)
target_link_libraries(hg_scalar_type_dispatch_tests PRIVATE hg::hg)
add_test(NAME hg_scalar_type_dispatch_tests COMMAND hg_scalar_type_dispatch_tests)

# Exercise scalar, collection, and bundle updates through Out::apply.
add_executable(
    hg_time_series_literal_tests
    node/scalar/time_series_literal_test.cpp
    value/scalar/test_scalar_provider.cpp)
target_include_directories(hg_time_series_literal_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/value/scalar")
target_link_libraries(hg_time_series_literal_tests PRIVATE hg::hg Catch2::Catch2WithMain)
catch_discover_tests(hg_time_series_literal_tests DISCOVERY_MODE PRE_TEST TEST_PREFIX "time_series_literal::")

add_library(test_shared_literal_sentinel SHARED type/test_shared_literal_sentinel.cpp)
target_link_libraries(test_shared_literal_sentinel PRIVATE hg::hg)
target_include_directories(test_shared_literal_sentinel PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/type")
set_target_properties(test_shared_literal_sentinel PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)

add_executable(
    hg_tests
    evaluation/context/evaluation_context_test.cpp
    evaluation/context/evaluation_scratch_test.cpp
    evaluation/context/context_time_series_test.cpp
    evaluation/context/wall_clock_test.cpp
    evaluation/engine/realtime_evaluation_engine_test.cpp
    evaluation/engine/simulation_evaluation_engine_test.cpp
    evaluation/engine/graph_run_limits_test.cpp
    evaluation/engine/evaluation_profile_test.cpp
    evaluation/engine/evaluation_profiler_test.cpp
    evaluation/engine/evaluation_profiler_report_test.cpp
    evaluation/lifecycle/runtime_lifecycle_test.cpp
    evaluation/borrowed_input_test.cpp
    evaluation/map_runtime_node_test.cpp
    evaluation/map_test.cpp
    evaluation/reduce_test.cpp
    evaluation/try_except_test.cpp
    evaluation/graph_try_except_test.cpp
    evaluation/mesh_test.cpp
    evaluation/mesh_settling_patterns_test.cpp
    evaluation/mesh_structured_patterns_test.cpp
    evaluation/switch_test.cpp
    evaluation/dispatch_cast_test.cpp
    evaluation/dispatch_test.cpp
    evaluation/dispatch_composition_patterns_test.cpp
    evaluation/dispatch_validity_patterns_test.cpp
    evaluation/nested_graph_test.cpp
    evaluation/nested_graph_owner_test.cpp
    evaluation/scheduling/timed_scheduling_test.cpp
    evaluation/scheduling/runtime_scheduling_test.cpp
    evaluation/storage/runtime_storage_test.cpp
    evaluation/storage/runtime_views_test.cpp
    evaluation/storage/node_test.cpp
    evaluation/time_series/time_series_list_test.cpp
    evaluation/time_series/time_series_list_getitem_test.cpp
    evaluation/time_series/time_series_bundle_test.cpp
    evaluation/time_series/fixed_collection_changes_test.cpp
    evaluation/time_series/constant_test.cpp
    evaluation/time_series/default_test.cpp
    evaluation/time_series/time_series_dict_test.cpp
    evaluation/time_series/tsd_preserved_regressions_test.cpp
    evaluation/time_series/valid_items_tsd_test.cpp
    evaluation/time_series/time_series_dict_getitem_test.cpp
    evaluation/time_series/time_series_reference_test.cpp
    evaluation/service_test.cpp
    evaluation/service_feedback_composition_test.cpp
    evaluation/service_queue_test.cpp
    evaluation/service_queue_patterns_test.cpp
    evaluation/multiservice_test.cpp
    evaluation/reference_service_test.cpp
    evaluation/subscription_service_test.cpp
    evaluation/time_series/time_series_set_test.cpp
    evaluation/time_series/time_series_value_test.cpp
    evaluation/time_series/time_series_copy_test.cpp
    evaluation/time_series/window_output_test.cpp
    evaluation/time_series/queue_message_reader_test.cpp
    evaluation/time_series/queue_node_test.cpp
    evaluation/time_series/queue_test.cpp
    evaluation/time_series/runtime_graph_queue_test.cpp
    evaluation/time_series/tick_serializer_test.cpp
    evaluation/time_series/tick_format_test.cpp
    evaluation/time_series/feedback_test.cpp
    evaluation/time_series/feedback_patterns_test.cpp
    evaluation/time_series/feedback_alternatives_test.cpp
    evaluation/time_series/feedback_collection_lifecycle_patterns_test.cpp
    evaluation/validity/input_activity_test.cpp
    evaluation/validity/invalidation_behavior_test.cpp
    evaluation/validity/optional_input_test.cpp
    evaluation/validity/all_valid_input_test.cpp
    evaluation/validity/runtime_validity_test.cpp
    graph/compiled_graph_test.cpp
    graph/service_binding_test.cpp
    node/aggregate_node_test.cpp
    node/input_test.cpp
    node/node_template_test.cpp
    node/node_promotion_test.cpp
    node/runtime_signature_node_test.cpp
    node/output_test.cpp
    node/scalar/dict_test.cpp
    node/scalar/list_test.cpp
    node/scalar/set_test.cpp
    node/scalar_state_test.cpp
    testing/graph_run_test.cpp
    testing/graph_run_output_test.cpp
    type/type_system_test.cpp
    type/type_registry_test.cpp
    type/type_name_formatting_test.cpp
    type/hierarchical_scalar_type_test.cpp
    type/schema_test.cpp
    type/test_hierarchical_scalar_provider.cpp
    type/type_variable_test.cpp
    type/time_series_dict_type_test.cpp
    type/time_series_bundle_type_test.cpp
    type/time_series_list_type_test.cpp
    type/time_series_set_type_test.cpp
    type/time_series_reference_type_test.cpp
    type/window_period_test.cpp
    type/time_series_provider_test.cpp
    type/operator_specificity_test.cpp
    utils/adaptive_set_test.cpp
    utils/allocator_test.cpp
    utils/buffer_test.cpp
    utils/contiguous_bunch_test.cpp
    utils/hash_dictionary_test.cpp
    utils/hash_set_test.cpp
    utils/index_test.cpp
    utils/linear_hash_table_test.cpp
    utils/literal_test.cpp
    utils/named_argument_test.cpp
    utils/occupancy_index_test.cpp
    utils/reflection_test.cpp
    utils/runtime_bunch_test.cpp
    utils/schema_reflection_test.cpp
    utils/scope_exit_test.cpp
    utils/sparse_bunch_test.cpp
    utils/symbol_test.cpp
    utils/tagged_ptr_test.cpp
    utils/to_vector_emplace_test.cpp
    utils/version_test.cpp
    value/global_state_test.cpp
    value/scalar/builtins_test.cpp
    value/scalar/time_of_day_test.cpp
    value/scalar/literal_sentinel_test.cpp
    value/scalar/bundle_test.cpp
    value/scalar/capability_test.cpp
    value/scalar/dict/mutable_test.cpp
    value/scalar/dict/storage_test.cpp
    value/scalar/dict/value_test.cpp
    value/scalar/dispatch_test.cpp
    value/scalar/enum_test.cpp
    value/scalar/format_test.cpp
    value/scalar/erased_value_test.cpp
    value/scalar/fallible_operations_test.cpp
    value/scalar/list/mutable_test.cpp
    value/scalar/list/storage_test.cpp
    value/scalar/list/value_test.cpp
    value/scalar/opaque_test.cpp
    value/scalar/set/mutable_test.cpp
    value/scalar/set/storage_test.cpp
    value/scalar/set/value_test.cpp
    value/scalar/storage_test.cpp
    value/scalar/string_storage_test.cpp
    value/scalar/bytes_storage_test.cpp
    value/scalar/buffer_storage_test.cpp
    value/scalar/portable_buffer_codec_test.cpp
    value/scalar/storage_traits_test.cpp
    value/scalar/struct_test.cpp
    value/scalar/tuple_test.cpp
    value/scalar/test_scalar_provider.cpp
    value/scalar/value_test.cpp
    value/scalar/visitor_test.cpp
    value/scalar/view_test.cpp
    value/time_series/state_test.cpp
    value/time_series_view_test.cpp
    value/time_series/dict/storage_test.cpp
    value/time_series/list/storage_test.cpp
    value/time_series/reference/storage_test.cpp
    value/time_series/set/storage_test.cpp
    wiring/dispatch_selector_test.cpp
    wiring/graph_template_test.cpp
    wiring/with_signature_test.cpp
    wiring/context_time_series_test.cpp
    wiring/inherited_time_series_test.cpp
    wiring/late_bound_wiring_test.cpp
    wiring/compilation_order_test.cpp
    wiring/graph_argument_test.cpp
    wiring/graph_literal_forwarding_test.cpp
    wiring/graph_wiring_test.cpp
    wiring/wiring_defaults_test.cpp
    wiring/graph_wiring_structure_test.cpp
    wiring/wiring_point_methods_test.cpp
    wiring/fallible_identity_test.cpp
    wiring/map_call_test.cpp
    wiring/map_test.cpp
    wiring/reduce_test.cpp
    wiring/mesh_test.cpp
    wiring/switch_test.cpp
    wiring/operator_test.cpp
    wiring/optional_wiring_test.cpp
    wiring/requirement_test.cpp
    wiring/service_test.cpp
    wiring/resolver_test.cpp
    wiring/inference_test.cpp
    wiring/time_series_bundle_wiring_test.cpp
    wiring/wiring_materialisation_test.cpp
    wiring/variadic_collection_wiring_test.cpp
    wiring/variadic_wiring_test.cpp
    wiring/time_series_dict_wiring_test.cpp
    wiring/time_series_list_wiring_test.cpp
    wiring/time_series_reference_wiring_test.cpp
    wiring/type_mapping_test.cpp
)
target_link_libraries(hg_tests PRIVATE hg::hg Catch2::Catch2WithMain test_shared_schema_provider
                                      test_shared_literal_sentinel)
# Keep Catch2 discovery files in the build tree because XDG_RUNTIME_DIR may be unavailable to sandboxed builds.
set(catch2_environment "${CMAKE_CURRENT_BINARY_DIR}/catch2_environment.cmake")
file(GENERATE OUTPUT "${catch2_environment}"
     CONTENT "set(ENV{XDG_RUNTIME_DIR} [==[${CMAKE_CURRENT_BINARY_DIR}]==])\n")
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${catch2_environment}")

catch_discover_tests(hg_tests DISCOVERY_MODE PRE_TEST)

add_executable(
    hg_library_tests
    library/add_test.cpp
    library/analytical_test.cpp
    library/boolean_reduction_test.cpp
    library/collection_test.cpp
    library/collection_reduction_test.cpp
    library/collection_composition_patterns_test.cpp
    library/collect_test.cpp
    library/copy_with_test.cpp
    library/conversion_test.cpp
    library/emit_test.cpp
    library/emit_lifecycle_patterns_test.cpp
    library/history_lifecycle_patterns_test.cpp
    library/operators_test.cpp
    library/scalar_collection_test.cpp
    library/buffering_test.cpp
    library/buffering_lifecycle_patterns_test.cpp
    library/cast_test.cpp
    library/debounce_test.cpp
    library/dictionary_transform_composition_patterns_test.cpp
    library/deep_nested_map_removal_patterns_test.cpp
    library/deep_reduce_pipeline_patterns_test.cpp
    library/free_bundle_collection_patterns_test.cpp
    library/overload_registration_test.cpp
    library/merge_test.cpp
    library/reference_consumer_test.cpp
    library/reference_composition_patterns_test.cpp
    library/reduce_composition_patterns_test.cpp
    library/reduce_nested_validity_patterns_test.cpp
    library/running_test.cpp
    library/stateful_test.cpp
    library/stream_test.cpp
    library/string_test.cpp
    library/string_regex_test.cpp
    library/string_collection_test.cpp
    library/string_format_test.cpp
    library/map_dict_test.cpp
    library/map_dict_composition_patterns_test.cpp
    library/map_projection_patterns_test.cpp
    library/per_key_reset_patterns_test.cpp
    value/scalar/test_scalar_provider.cpp
    library/tick_selection_test.cpp
    library/tick_serialization_test.cpp
    library/protocol_framing_test.cpp
    library/protocol_connection_test.cpp
    library/in_process_transport_test.cpp
    library/in_process_remote_service_test.cpp
    library/remote_transports_test.cpp
    library/remote_service_test.cpp
    library/remote_service_connection_test.cpp
    library/remote_service_discovery_test.cpp
    library/timed_test.cpp
    library/window_test.cpp
    library/window_reference_test.cpp
    library/temporal_test.cpp
    library/timed_lifecycle_patterns_test.cpp
    library/mapped_timed_sources_test.cpp
    library/nested_sampling_patterns_test.cpp
    library/duration_selection_patterns_test.cpp
    library/predicate_filter_patterns_test.cpp
    library/named_set_composition_patterns_test.cpp
    library/tsd_transform_test.cpp
    library/service_patterns_test.cpp
    library/service_collection_patterns_test.cpp
    library/service_composition_test.cpp
    library/service_specialization_patterns_test.cpp
    library/service_structured_patterns_test.cpp
    library/graph_utilities_test.cpp
    library/range_test.cpp
    library/enum_test.cpp
    library/operator_parity_test.cpp)
target_link_libraries(hg_library_tests PRIVATE hg::library Catch2::Catch2WithMain)
target_compile_options(hg_library_tests PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
catch_discover_tests(hg_library_tests DISCOVERY_MODE PRE_TEST)

# Each test case runs in a separate process because HG logging initialization is process-wide.
add_executable(hg_logging_initialization_tests
    library/logging_initialization_test.cpp
    library/logging_api_test.cpp
    library/log_test.cpp
    value/scalar/test_scalar_provider.cpp)
target_link_libraries(hg_logging_initialization_tests PRIVATE hg::library Catch2::Catch2WithMain)
catch_discover_tests(hg_logging_initialization_tests DISCOVERY_MODE PRE_TEST)

foreach(test_target hg_tests hg_library_tests hg_declaration_identity_tests hg_scalar_literal_tests
                    hg_scalar_runtime_registry_tests hg_time_series_literal_tests hg_logging_initialization_tests)
    if(MSVC)
        target_compile_options(${test_target} PRIVATE /bigobj)
        target_compile_definitions(${test_target} PRIVATE CATCH_CONFIG_NO_CPP17_STRING_VIEW)
        target_compile_options(${test_target} PRIVATE "/FI${CMAKE_CURRENT_SOURCE_DIR}/utils/msvc_catch_unique_name.hpp")
        get_target_property(test_sources ${test_target} SOURCES)
        foreach(test_source IN LISTS test_sources)
            string(MAKE_C_IDENTIFIER "hg_${test_source}_" test_source_id)
            set_property(SOURCE "${test_source}" APPEND PROPERTY COMPILE_DEFINITIONS
                         "HG_TEST_SOURCE_ID=${test_source_id}")
        endforeach()
    endif()
endforeach()

foreach(test_target hg_tests hg_library_tests hg_declaration_identity_tests hg_scalar_literal_tests
                    hg_scalar_runtime_registry_tests hg_time_series_literal_tests hg_logging_initialization_tests)
    if(WIN32)
        # Ninja needs DLL dependencies to refresh staged copies when import libraries are unchanged.
        set_property(TARGET ${test_target} APPEND PROPERTY LINK_DEPENDS "$<TARGET_RUNTIME_DLLS:${test_target}>")
        add_custom_command(
            TARGET ${test_target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    $<TARGET_RUNTIME_DLLS:${test_target}>
                    $<TARGET_FILE_DIR:${test_target}>
            COMMAND_EXPAND_LISTS
        )
    endif()
endforeach()

if(HG_TEST_COMPILE_O1)
    foreach(test_target
            test_shared_schema_provider
            test_shared_declarations_provider
            test_shared_literal_sentinel
            hg_declaration_identity_tests
            hg_scalar_literal_tests
            hg_scalar_runtime_registry_tests
            hg_scalar_type_dispatch_tests
            hg_time_series_literal_tests
            hg_tests
            hg_library_tests
            hg_logging_initialization_tests)
        target_compile_options(
            ${test_target}
            PRIVATE
                $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-O1>
                $<$<CXX_COMPILER_ID:MSVC>:/O1>
        )
    endforeach()
endif()

find_package(Python3 3.13 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_custom_target(
        test-coverage-report
        COMMAND
            "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/test_coverage.py" "$<TARGET_FILE:hg_tests>"
            --dimensions "${PROJECT_SOURCE_DIR}/docs/development/testing.md"
            --output "${PROJECT_BINARY_DIR}/test-coverage.md"
            --check
        COMMAND
            "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/test_coverage.py"
            "$<TARGET_FILE:hg_library_tests>"
            --dimensions "${PROJECT_SOURCE_DIR}/docs/development/testing.md"
            --output "${PROJECT_BINARY_DIR}/library-test-coverage.md"
            --check
        COMMAND
            "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/test_coverage.py"
            "$<TARGET_FILE:hg_declaration_identity_tests>"
            --dimensions "${PROJECT_SOURCE_DIR}/docs/development/testing.md"
            --output "${PROJECT_BINARY_DIR}/declaration-test-coverage.md"
            --check
        COMMAND
            "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/test_coverage.py"
            "$<TARGET_FILE:hg_scalar_literal_tests>"
            --dimensions "${PROJECT_SOURCE_DIR}/docs/development/testing.md"
            --output "${PROJECT_BINARY_DIR}/scalar-literal-test-coverage.md"
            --check
        COMMAND
            "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/test_coverage.py"
            "$<TARGET_FILE:hg_scalar_runtime_registry_tests>"
            --dimensions "${PROJECT_SOURCE_DIR}/docs/development/testing.md"
            --output "${PROJECT_BINARY_DIR}/scalar-runtime-registry-test-coverage.md"
            --check
        COMMAND
            "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/test_coverage.py"
            "$<TARGET_FILE:hg_time_series_literal_tests>"
            --dimensions "${PROJECT_SOURCE_DIR}/docs/development/testing.md"
            --output "${PROJECT_BINARY_DIR}/time-series-literal-test-coverage.md"
            --check
        DEPENDS hg_tests hg_library_tests hg_declaration_identity_tests hg_scalar_literal_tests
                hg_scalar_runtime_registry_tests hg_time_series_literal_tests
        VERBATIM
    )
endif()
