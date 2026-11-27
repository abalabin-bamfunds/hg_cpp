cmake_minimum_required(VERSION 3.31)

project(hg_browser_remote LANGUAGES CXX)

option(HG_BROWSER_REMOTE_BUILD_WASM_TESTS "Build browser remote WebAssembly integration fixtures" OFF)
option(HG_BROWSER_REMOTE_BUILD_TEST_SERVER "Build the native browser remote integration server" OFF)

if(NOT TARGET hg::hg)
    find_package(hg CONFIG REQUIRED)
endif()
if(NOT TARGET hg::browser)
    add_subdirectory(.. browser)
endif()

if(EMSCRIPTEN)
    set(browser_remote_library_type STATIC)
else()
    set(browser_remote_library_type SHARED)
endif()

add_library(hg_browser_remote ${browser_remote_library_type} src/remote_transport.cpp src/websocket_runtime.cpp)
add_library(hg::browser_remote ALIAS hg_browser_remote)
target_compile_features(hg_browser_remote PUBLIC cxx_std_23)
target_link_libraries(hg_browser_remote PUBLIC hg::browser hg::library)
target_include_directories(
    hg_browser_remote
    PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
set_target_properties(hg_browser_remote PROPERTIES CXX_EXTENSIONS OFF WINDOWS_EXPORT_ALL_SYMBOLS ON)

if(EMSCRIPTEN AND HG_BROWSER_REMOTE_BUILD_WASM_TESTS)
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tests/wasm")
    configure_file(../js/api.mjs tests/wasm/api.mjs COPYONLY)
    configure_file(../js/codec.mjs tests/wasm/codec.mjs COPYONLY)
    configure_file(../js/worker.mjs tests/wasm/worker.mjs COPYONLY)
    configure_file(tests/wasm/remote_integration.mjs tests/wasm/remote_integration.mjs COPYONLY)
    configure_file(tests/wasm/remote_integration.html tests/wasm/remote_integration.html COPYONLY)
    add_executable(hg_browser_remote_wasm_integration tests/wasm/remote_graph.cpp)
    target_link_libraries(hg_browser_remote_wasm_integration PRIVATE hg::browser_remote hg::browser_wasm)
    set_target_properties(hg_browser_remote_wasm_integration PROPERTIES
        OUTPUT_NAME hg_browser_remote_wasm_integration
        SUFFIX ".mjs"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tests/wasm"
    )
endif()

if(HG_BROWSER_REMOTE_BUILD_TEST_SERVER AND NOT EMSCRIPTEN)
    if(NOT TARGET hg::web)
        message(FATAL_ERROR "HG_BROWSER_REMOTE_BUILD_TEST_SERVER requires hg::web")
    endif()
    add_executable(hg_browser_remote_test_server tests/native/remote_server.cpp)
    target_compile_features(hg_browser_remote_test_server PRIVATE cxx_std_23)
    target_link_libraries(hg_browser_remote_test_server PRIVATE hg::web)
    set_target_properties(hg_browser_remote_test_server PROPERTIES CXX_EXTENSIONS OFF)
endif()
