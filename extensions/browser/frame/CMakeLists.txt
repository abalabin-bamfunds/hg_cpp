cmake_minimum_required(VERSION 3.31)

project(hg_browser_frame LANGUAGES CXX)

if(NOT TARGET hg::browser OR NOT TARGET hg::frame)
    message(FATAL_ERROR "hg_browser_frame requires hg::browser and hg::frame targets")
endif()

add_library(hg_browser_frame STATIC src/register.cpp)
add_library(hg::browser_frame ALIAS hg_browser_frame)
target_compile_features(hg_browser_frame PUBLIC cxx_std_23)
target_link_libraries(hg_browser_frame PUBLIC hg::browser hg::frame)
target_include_directories(hg_browser_frame PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
set_target_properties(hg_browser_frame PROPERTIES CXX_EXTENSIONS OFF)

configure_file(js/frame-codecs.mjs frame-codecs.mjs COPYONLY)

include(CTest)
if(BUILD_TESTING)
    find_package(Catch2 3 CONFIG REQUIRED)
    add_executable(hg_browser_frame_test tests/browser_frame_test.cpp)
    target_link_libraries(hg_browser_frame_test PRIVATE hg::browser_frame Catch2::Catch2WithMain)
    add_test(NAME hg_browser_frame_test COMMAND hg_browser_frame_test)

    find_program(NODE_EXECUTABLE node)
    if(NODE_EXECUTABLE)
        add_test(NAME hg_browser_frame_js_codec_test
                 COMMAND "${NODE_EXECUTABLE}" --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/frame-codecs.test.mjs")
    endif()
endif()

if(EMSCRIPTEN AND TARGET hg_browser_wasm AND HG_BROWSER_BUILD_WASM_TESTS)
    get_target_property(browser_source_dir hg_browser SOURCE_DIR)
    set(frame_wasm_test_dir "${CMAKE_CURRENT_BINARY_DIR}/tests/wasm")
    file(MAKE_DIRECTORY "${frame_wasm_test_dir}")

    foreach(module IN ITEMS api.mjs codec.mjs worker.mjs)
        configure_file("${browser_source_dir}/js/${module}" "${frame_wasm_test_dir}/${module}" COPYONLY)
    endforeach()
    configure_file(js/frame-codecs.mjs "${frame_wasm_test_dir}/frame-codecs.mjs" COPYONLY)
    configure_file(tests/wasm/frame-integration.html "${frame_wasm_test_dir}/frame-integration.html" COPYONLY)
    configure_file(tests/wasm/frame-integration.mjs "${frame_wasm_test_dir}/frame-integration.mjs" COPYONLY)

    add_executable(hg_browser_frame_wasm_integration tests/wasm/integration_graph.cpp)
    target_link_libraries(hg_browser_frame_wasm_integration PRIVATE hg::browser_frame hg::browser_wasm)
    set_target_properties(hg_browser_frame_wasm_integration PROPERTIES
        OUTPUT_NAME hg_browser_frame_wasm_integration
        SUFFIX .mjs
        RUNTIME_OUTPUT_DIRECTORY "${frame_wasm_test_dir}"
    )
endif()
