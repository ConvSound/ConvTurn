# Run explicitly with cmake -P to fetch the SDK and its submodules.
cmake_minimum_required(VERSION 3.25)
if(NOT CMAKE_ARGC EQUAL 4 OR CMAKE_ARGV3 STREQUAL "")
    message(FATAL_ERROR "Usage: cmake -P plugins/vst3/fetch-sdk.cmake path/to/new/checkout")
endif()
get_filename_component(dst "${CMAKE_ARGV3}" ABSOLUTE)
if(EXISTS "${dst}" OR IS_SYMLINK "${dst}")
    message(FATAL_ERROR "Use a new directory or set CT_SDK to an existing checkout.")
endif()

find_package(Git REQUIRED)
set(tag v3.8.1_build_84)
set(revision 3cdf9ca5d1f5b1b21e0a86832aa4abe55607bd96)
execute_process(COMMAND "${GIT_EXECUTABLE}" clone --branch "${tag}" --depth 1 --
                https://github.com/steinbergmedia/vst3sdk.git "${dst}"
                COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${dst}" rev-parse HEAD
                OUTPUT_VARIABLE head OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
if(NOT head STREQUAL revision)
    message(FATAL_ERROR "Unexpected SDK revision. Stopping before submodule checkout.")
endif()
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${dst}" submodule update --init --depth 1 --
                base cmake pluginterfaces public.sdk vstgui4 COMMAND_ERROR_IS_FATAL ANY)
