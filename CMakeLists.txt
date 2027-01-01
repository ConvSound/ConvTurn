cmake_minimum_required(VERSION 3.25)
option(CT_PORTABLE "Use portable DSP and VSTGUI even on macOS" OFF)
option(CT_PLUGIN "Build the VST3 plug-in" OFF)
option(CT_TESTS "Build the native checks and benchmark" OFF)
option(CT_EXAMPLES "Build the C++ streaming and rendering examples" OFF)

if(CT_PLUGIN AND CMAKE_HOST_APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET
   AND (NOT CMAKE_SYSTEM_NAME OR CMAKE_SYSTEM_NAME STREQUAL "Darwin"))
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "macOS deployment target")
endif()
project(ConvTurn VERSION 1.0.0 LANGUAGES CXX)

# Select by target system, including when cross-compiling from a Mac.
set(ct_native_mac OFF)
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND NOT CT_PORTABLE)
    set(ct_native_mac ON)
endif()

# Preserve NaN/Inf checks and the order of reductions, including in hosts
# built in the SDK's directory scope (which can enable fast math).
function(ct_precise_math target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /fp:precise /utf-8)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -fno-fast-math -ffp-contract=off)
        if(WIN32 AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
            # Keep whole-hop and staged transfers bit-identical with MinGW math.
            target_compile_options(${target} PRIVATE -frounding-math)
        endif()
    endif()
endfunction()

add_library(convturn STATIC
    cpp/src/engine.cpp
    cpp/src/front.cpp
    cpp/src/pressure.cpp
    cpp/src/transfer.cpp
    cpp/src/staged_rows.cpp
    cpp/src/stream.cpp
    cpp/src/continuity.cpp)
add_library(ConvTurn::convturn ALIAS convturn)
set_target_properties(convturn PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_EXTENSIONS OFF)
target_compile_features(convturn PUBLIC cxx_std_20)
if(ct_native_mac)
    target_compile_definitions(convturn PRIVATE CT_USE_ACCELERATE=1)
    target_link_libraries(convturn PRIVATE "-framework Accelerate")
    # Keep the original Apple Clang contraction policy for this DSP path.
    target_compile_options(convturn PRIVATE -fno-fast-math)
else()
    ct_precise_math(convturn)
endif()
if(MSVC)
    target_compile_options(convturn PRIVATE /W4)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(convturn PRIVATE -Wall -Wextra)
endif()
target_include_directories(convturn PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/cpp/include>
    $<INSTALL_INTERFACE:include>)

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
    add_executable(ct_render examples/cpp/render.cpp)
    target_link_libraries(ct_render PRIVATE ConvTurn::convturn)
    ct_precise_math(ct_render)
endif()

if(CT_TESTS)
    enable_testing()
    add_subdirectory(cpp/tests)
endif()

if(CT_PLUGIN)
    enable_language(C)
    if(APPLE)
        enable_language(OBJCXX)
    endif()
    add_subdirectory(plugins/vst3)
endif()
