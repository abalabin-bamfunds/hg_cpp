cmake_minimum_required(VERSION 3.31)

project(hg_browser_frame_tests LANGUAGES CXX)

include(CTest)
find_package(hg CONFIG REQUIRED)

add_subdirectory(../../browser browser)
add_subdirectory(../../frame frame)
add_subdirectory(.. browser_frame)
