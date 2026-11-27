cmake_minimum_required(VERSION 3.31)

project(hg_browser LANGUAGES CXX)

option(HG_BROWSER_BUILD_EXAMPLES "Build the browser graph example" ${PROJECT_IS_TOP_LEVEL})
option(HG_BROWSER_BUILD_WASM_TESTS "Build browser WebAssembly integration fixtures" OFF)

if(NOT TARGET hg::hg)
    find_package(hg CONFIG REQUIRED)
endif()

if(EMSCRIPTEN)
    set(browser_library_type STATIC)
else()
    set(browser_library_type SHARED)
endif()

add_library(hg_browser ${browser_library_type} src/adaptor.cpp src/adaptor_definition.cpp src/browser_wiring_scope.cpp
                       src/cycle_outputs.cpp
                       src/browser_literal.cpp src/browser_types.cpp src/browser_values.cpp src/graph_host.cpp
                       src/port_nodes.cpp src/service_adaptors.cpp
                       src/wasm_registry.cpp)
add_library(hg::browser ALIAS hg_browser)
target_compile_features(hg_browser PUBLIC cxx_std_23)
target_compile_definitions(hg_browser PRIVATE HG_BROWSER_BUILDING_LIBRARY)
target_link_libraries(hg_browser PUBLIC hg::hg hg::library)
target_include_directories(hg_browser PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
set_target_properties(hg_browser PROPERTIES CXX_EXTENSIONS OFF WINDOWS_EXPORT_ALL_SYMBOLS ON)

if(EMSCRIPTEN)
    configure_file(js/api.mjs api.mjs COPYONLY)
    configure_file(js/codec.mjs codec.mjs COPYONLY)
    configure_file(js/worker.mjs worker.mjs COPYONLY)

    add_library(hg_browser_wasm INTERFACE)
    add_library(hg::browser_wasm ALIAS hg_browser_wasm)
    target_sources(hg_browser_wasm INTERFACE "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/wasm_bindings.cpp>")
    target_link_libraries(hg_browser_wasm INTERFACE hg::browser)
    target_link_options(
        hg_browser_wasm
        INTERFACE
            --bind
            -sWASM_LEGACY_EXCEPTIONS=1
            -sMIN_SAFARI_VERSION=150200
            -sWASM_BIGINT=1
            -sEXPORT_EXCEPTION_HANDLING_HELPERS=1
            -sMODULARIZE=1
            -sEXPORT_ES6=1
            -sENVIRONMENT=web,worker,node
            -sALLOW_MEMORY_GROWTH=0
            -sINITIAL_MEMORY=134217728
            -sEXPORTED_RUNTIME_METHODS=HEAPU8,getExceptionMessage,decrementExceptionRefcount,getCppExceptionTag
    )
    if(HG_BROWSER_BUILD_EXAMPLES)
        configure_file(examples/index.html index.html COPYONLY)
        configure_file(examples/main.mjs main.mjs COPYONLY)
        add_executable(hg_browser_wasm_example examples/echo_graph.cpp)
        target_link_libraries(hg_browser_wasm_example PRIVATE hg::browser_wasm)
        set_target_properties(hg_browser_wasm_example PROPERTIES OUTPUT_NAME hg_browser_wasm SUFFIX ".mjs")
    endif()
    if(HG_BROWSER_BUILD_WASM_TESTS)
        file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tests/wasm")
        configure_file(tests/wasm/integration.mjs tests/wasm/integration.mjs COPYONLY)
        configure_file(tests/wasm/integration.html tests/wasm/integration.html COPYONLY)
        configure_file(tests/wasm/provider-codecs.mjs tests/wasm/provider-codecs.mjs COPYONLY)
        configure_file(js/api.mjs tests/wasm/api.mjs COPYONLY)
        configure_file(js/codec.mjs tests/wasm/codec.mjs COPYONLY)
        configure_file(js/worker.mjs tests/wasm/worker.mjs COPYONLY)
        add_executable(hg_browser_wasm_integration tests/wasm/integration_graph.cpp)
        target_link_libraries(hg_browser_wasm_integration PRIVATE hg::browser_wasm)
        set_target_properties(hg_browser_wasm_integration PROPERTIES OUTPUT_NAME hg_browser_wasm_integration
                                                                      SUFFIX ".mjs"
                                                                      RUNTIME_OUTPUT_DIRECTORY
                                                                          "${CMAKE_CURRENT_BINARY_DIR}/tests/wasm")
    endif()
endif()

include(CTest)
if(BUILD_TESTING)
    find_package(Catch2 3 CONFIG REQUIRED)
    add_executable(hg_browser_test tests/browser_test.cpp)
    target_link_libraries(hg_browser_test PRIVATE hg::browser Catch2::Catch2WithMain)
    add_test(NAME hg_browser_test COMMAND hg_browser_test)
endif()
