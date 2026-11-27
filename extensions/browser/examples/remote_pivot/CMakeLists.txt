cmake_minimum_required(VERSION 3.31)

project(hg_browser_remote_pivot LANGUAGES CXX)

option(BUILD_TESTING "Build extension tests" OFF)

if(NOT TARGET hg::hg)
    find_package(hg CONFIG REQUIRED)
endif()

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/site")
foreach(asset IN ITEMS index.html main.mjs)
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/${asset}" "${CMAKE_CURRENT_BINARY_DIR}/site/${asset}" COPYONLY)
endforeach()
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/../../js/api.mjs" "${CMAKE_CURRENT_BINARY_DIR}/site/api.mjs" COPYONLY)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/../../js/codec.mjs" "${CMAKE_CURRENT_BINARY_DIR}/site/codec.mjs" COPYONLY)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/../../js/worker.mjs" "${CMAKE_CURRENT_BINARY_DIR}/site/worker.mjs" COPYONLY)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/../../frame/js/frame-codecs.mjs"
               "${CMAKE_CURRENT_BINARY_DIR}/site/frame-codecs.mjs" COPYONLY)

if(EMSCRIPTEN)
    add_subdirectory("../../../frame" frame)
    add_subdirectory("../../" browser)
    add_subdirectory("../../frame" browser_frame)
    add_subdirectory("../../remote" browser_remote)

    add_executable(hg_browser_remote_pivot_wasm remote_graph.cpp)
    target_link_libraries(hg_browser_remote_pivot_wasm PRIVATE hg::browser_wasm hg::browser_frame hg::browser_remote
                                                               hg::frame)
    set_target_properties(hg_browser_remote_pivot_wasm PROPERTIES OUTPUT_NAME hg_browser_remote_pivot SUFFIX .mjs
                                                                    RUNTIME_OUTPUT_DIRECTORY
                                                                        "${CMAKE_CURRENT_BINARY_DIR}/site")
else()
    add_subdirectory("../../../frame" frame)

    add_executable(hg_browser_remote_pivot_server native_server.cpp)
    target_compile_features(hg_browser_remote_pivot_server PRIVATE cxx_std_23)
    target_link_libraries(hg_browser_remote_pivot_server PRIVATE hg::web hg::frame)
    set_target_properties(hg_browser_remote_pivot_server PROPERTIES CXX_EXTENSIONS OFF)
endif()
