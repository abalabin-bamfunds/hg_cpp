cmake_minimum_required(VERSION 3.31)

project(hg_adaptors VERSION 0.1.0 LANGUAGES CXX)

include(CTest)
include(GNUInstallDirs)

if(NOT TARGET hg::library)
    find_package(hg CONFIG REQUIRED)
endif()

add_library(hg_adaptors SHARED src/stream.cpp)
add_library(hg::adaptors ALIAS hg_adaptors)
target_compile_features(hg_adaptors PUBLIC cxx_std_23)
target_link_libraries(hg_adaptors PUBLIC hg::library)
target_compile_definitions(hg_adaptors PRIVATE HG_ADAPTORS_BUILDING_LIBRARY)
target_include_directories(
    hg_adaptors
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
if(APPLE)
    set(adaptors_library_install_rpath "@loader_path")
else()
    set(adaptors_library_install_rpath "$ORIGIN")
endif()
set_target_properties(
    hg_adaptors
    PROPERTIES
        CXX_EXTENSIONS OFF
        EXPORT_NAME adaptors
        INSTALL_RPATH "${adaptors_library_install_rpath}"
        INSTALL_RPATH_USE_LINK_PATH FALSE
        WINDOWS_EXPORT_ALL_SYMBOLS ON
)

install(
    TARGETS hg_adaptors
    EXPORT hgTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
)
install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(HG_BUILD_PYTHON)
    find_package(Python 3.12 COMPONENTS Interpreter Development.Module Development.SABIModule REQUIRED)

    if(NOT TARGET hg::python)
        find_package(hg CONFIG REQUIRED COMPONENTS python)
    endif()

    execute_process(
        COMMAND "${Python_EXECUTABLE}" -m nanobind --cmake_dir
        OUTPUT_VARIABLE adaptors_nanobind_cmake_dir
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE adaptors_nanobind_result
    )
    if(NOT adaptors_nanobind_result EQUAL 0)
        message(FATAL_ERROR "nanobind is required to build the hg-adaptors Python module")
    endif()
    list(PREPEND CMAKE_PREFIX_PATH "${adaptors_nanobind_cmake_dir}")
    find_package(nanobind CONFIG REQUIRED)

    nanobind_add_module(_hg_adaptors STABLE_ABI NB_SHARED python/src/python.cpp)
    target_compile_features(_hg_adaptors PRIVATE cxx_std_23)
    target_link_libraries(_hg_adaptors PRIVATE hg::python hg::adaptors)

    set(adaptors_python_package_dir "${CMAKE_CURRENT_BINARY_DIR}/python/hg_adaptors")
    file(MAKE_DIRECTORY "${adaptors_python_package_dir}")
    configure_file(python/hg_adaptors/__init__.py "${adaptors_python_package_dir}/__init__.py" COPYONLY)
    configure_file(python/hg_adaptors/stream.py "${adaptors_python_package_dir}/stream.py" COPYONLY)

    if(APPLE)
        set(adaptors_install_rpath "@loader_path/../${CMAKE_INSTALL_LIBDIR}")
    elseif(WIN32)
        set(adaptors_install_rpath "")
    else()
        set(adaptors_install_rpath "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
    endif()
    set_target_properties(
        _hg_adaptors
        PROPERTIES
            LIBRARY_OUTPUT_DIRECTORY "${adaptors_python_package_dir}"
            RUNTIME_OUTPUT_DIRECTORY "${adaptors_python_package_dir}"
            BUILD_RPATH "$<TARGET_FILE_DIR:hg_adaptors>"
            INSTALL_RPATH "${adaptors_install_rpath}"
            INSTALL_RPATH_USE_LINK_PATH FALSE
    )

    if(WIN32)
        add_custom_command(
            TARGET _hg_adaptors POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    $<TARGET_RUNTIME_DLLS:_hg_adaptors> "$<TARGET_FILE_DIR:_hg_adaptors>"
            COMMAND_EXPAND_LISTS
            VERBATIM
        )
    endif()

    install(TARGETS _hg_adaptors LIBRARY DESTINATION hg_adaptors RUNTIME DESTINATION hg_adaptors)
    install(FILES python/hg_adaptors/__init__.py python/hg_adaptors/stream.py DESTINATION hg_adaptors)
    if(WIN32)
        install(FILES $<TARGET_RUNTIME_DLLS:_hg_adaptors> DESTINATION hg_adaptors)
    endif()

    if(BUILD_TESTING)
        execute_process(
            COMMAND "${Python_EXECUTABLE}" -c "import pytest"
            RESULT_VARIABLE adaptors_pytest_result
        )
        if(NOT adaptors_pytest_result EQUAL 0)
            message(FATAL_ERROR "pytest is required for hg-adaptors Python tests")
        endif()

        if(EXISTS "${CMAKE_BINARY_DIR}/bindings/python")
            set(adaptors_hgraph_python_dir "${CMAKE_BINARY_DIR}/bindings/python")
        elseif(DEFINED hg_DIR)
            get_filename_component(adaptors_hg_prefix "${hg_DIR}/../../.." ABSOLUTE)
            set(adaptors_hgraph_python_dir "${adaptors_hg_prefix}")
        endif()

        add_test(
            NAME hg_adaptors_python_tests
            COMMAND "${Python_EXECUTABLE}" -m pytest -q "${CMAKE_CURRENT_SOURCE_DIR}/tests_python"
        )
        set(adaptors_python_test_environment
            "PYTHONPATH=path_list_prepend:${CMAKE_CURRENT_BINARY_DIR}/python"
        )
        if(adaptors_hgraph_python_dir)
            list(APPEND adaptors_python_test_environment
                "PYTHONPATH=path_list_prepend:${adaptors_hgraph_python_dir}"
            )
        endif()
        set_tests_properties(
            hg_adaptors_python_tests
            PROPERTIES
                ENVIRONMENT_MODIFICATION "${adaptors_python_test_environment}"
        )
    endif()
endif()

if(BUILD_TESTING)
    if(NOT TARGET Catch2::Catch2WithMain)
        find_package(Catch2 3 CONFIG REQUIRED)
    endif()
    add_executable(hg_adaptors_tests tests/stream_test.cpp)
    target_link_libraries(hg_adaptors_tests PRIVATE hg::adaptors Catch2::Catch2WithMain)
    add_test(NAME hg_adaptors_tests COMMAND hg_adaptors_tests)
endif()
