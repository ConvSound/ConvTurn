cmake_minimum_required(VERSION 3.25)
option(CT_PLUGIN "Build the macOS VST3 plug-in" OFF)
option(CT_TESTS "Build the native checks and benchmark" OFF)
option(CT_EXAMPLES "Build the C++ streaming example" OFF)

if(CT_PLUGIN AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "macOS deployment target")
endif()
project(ConvTurn VERSION 0.9.0 LANGUAGES CXX)

if(NOT APPLE)
    message(FATAL_ERROR "The native engine requires Apple Accelerate. The Python package builds separately with pip.")
endif()

add_library(convturn STATIC
    cpp/src/engine.cpp
    cpp/src/front.cpp
    cpp/src/pressure.cpp
    cpp/src/transfer.cpp
    cpp/src/continuity.cpp)
add_library(ConvTurn::convturn ALIAS convturn)
set_target_properties(convturn PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_EXTENSIONS OFF)
target_compile_features(convturn PUBLIC cxx_std_20)
target_compile_options(convturn PRIVATE -Wall -Wextra -fno-fast-math)
target_include_directories(convturn PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/cpp/include>
    $<INSTALL_INTERFACE:include>)
target_link_libraries(convturn PRIVATE "-framework Accelerate")

if(PROJECT_IS_TOP_LEVEL)
    include(CMakePackageConfigHelpers)
    include(GNUInstallDirs)
    set(config_dir "${CMAKE_INSTALL_LIBDIR}/cmake/ConvTurn")
    write_basic_package_version_file(ConvTurnConfigVersion.cmake COMPATIBILITY SameMinorVersion)
    install(TARGETS convturn EXPORT ConvTurnTargets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
    install(FILES cpp/include/convturn/Engine.hpp DESTINATION include/convturn)
    install(EXPORT ConvTurnTargets FILE ConvTurnConfig.cmake
            NAMESPACE ConvTurn:: DESTINATION ${config_dir})
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/ConvTurnConfigVersion.cmake" DESTINATION ${config_dir})
    install(FILES LICENSE LICENSING.md TRADEMARKS.md DESTINATION ${CMAKE_INSTALL_DATADIR}/ConvTurn)
endif()

if(CT_EXAMPLES)
    add_executable(ct_stream examples/cpp/stream.cpp)
    target_link_libraries(ct_stream PRIVATE ConvTurn::convturn)
endif()

if(CT_TESTS)
    enable_testing()
    add_subdirectory(cpp/tests)
endif()

if(CT_PLUGIN)
    enable_language(C OBJCXX)
    add_subdirectory(plugins/vst3)
endif()
