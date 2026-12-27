# The SDK and the editor are optional. Only macOS needs Objective-C++.
option(CT_EDITOR "Build the plug-in editor" ON)
set(CT_SDK "${CMAKE_BINARY_DIR}/vst3sdk" CACHE PATH "Steinberg VST3 SDK checkout")
get_filename_component(sdk_root "${CT_SDK}" ABSOLUTE)
if(NOT EXISTS "${sdk_root}/public.sdk/source/vst/vstaudioeffect.h")
    message(FATAL_ERROR "Set CT_SDK to a complete VST3 SDK checkout. See docs/vst3.md.")
endif()
set(SMTG_CREATE_PLUGIN_LINK OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VST3_HOSTING_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ct_vstgui OFF)
if(CT_EDITOR AND NOT ct_native_mac)
    set(ct_vstgui ON)
endif()
if(ct_vstgui AND NOT EXISTS "${sdk_root}/vstgui4/CMakeLists.txt")
    message(FATAL_ERROR "Initialize the SDK's vstgui4 submodule or configure with -DCT_EDITOR=OFF.")
endif()
set(SMTG_ENABLE_VSTGUI_SUPPORT ${ct_vstgui} CACHE BOOL "" FORCE)
set(SMTG_CREATE_BUNDLE_FOR_WINDOWS ON CACHE BOOL "" FORCE)
if(ct_vstgui)
    set(VSTGUI_UISCRIPTING OFF CACHE BOOL "" FORCE)
    set(VSTGUI_ENABLE_XMLPARSER OFF CACHE BOOL "" FORCE)
endif()
set(SMTG_ENABLE_IOS_TARGETS OFF CACHE BOOL "" FORCE)
set(SMTG_BUILD_UNIVERSAL_BINARY OFF CACHE BOOL "" FORCE)
set(SMTG_RUN_VST_VALIDATOR OFF CACHE BOOL "" FORCE)
set(SMTG_CREATE_MODULE_INFO OFF CACHE BOOL "" FORCE)
set(SMTG_CODE_SIGN_IDENTITY_MAC "-" CACHE STRING "" FORCE)

# The SDK probes xcodebuild even for Ninja. With standalone Command Line Tools,
# use their actual package version for this probe, in this CMake process only.
if(APPLE AND NOT XCODE AND NOT DEFINED ENV{XCODE_VERSION})
    execute_process(COMMAND xcode-select -p OUTPUT_VARIABLE toolchain OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(toolchain MATCHES "/CommandLineTools$")
        execute_process(COMMAND pkgutil --pkg-info=com.apple.pkg.CLTools_Executables
            OUTPUT_VARIABLE receipt COMMAND_ERROR_IS_FATAL ANY)
        string(REGEX MATCH "version: ([0-9]+[.][0-9]+)" match "${receipt}")
        set(XCODE_VERSION "${CMAKE_MATCH_1}")
        set(ENV{XCODE_VERSION} "${XCODE_VERSION}")
        set(ct_restore_clt_probe TRUE)
        message(STATUS "Using Command Line Tools ${XCODE_VERSION} (no Xcode IDE required)")
    endif()
endif()
add_subdirectory("${sdk_root}" sdk EXCLUDE_FROM_ALL)
if(ct_restore_clt_probe)
    unset(ENV{XCODE_VERSION})
endif()
smtg_enable_vst3_sdk()
smtg_add_vst3plugin(ConvTurnRT convturn_vst.cpp ids.hpp)
target_link_libraries(ConvTurnRT PRIVATE convturn sdk)
target_compile_definitions(ConvTurnRT PRIVATE
    CT_PLUGIN_VERSION="${PROJECT_VERSION}" CT_HAS_EDITOR=$<BOOL:${CT_EDITOR}>)
ct_precise_math(ConvTurnRT)
if(WIN32)
    target_compile_definitions(ConvTurnRT PRIVATE NOMINMAX)
endif()

# Use the SDK package path for directory bundles on Windows and Linux.
# A macOS module is a native CMake bundle.
if(APPLE)
    set(bundle "$<TARGET_BUNDLE_DIR:ConvTurnRT>")
    configure_file(Info.plist.in Info.plist @ONLY)
    set_property(TARGET ConvTurnRT PROPERTY MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_BINARY_DIR}/Info.plist")
    set_property(TARGET ConvTurnRT APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/Info.plist")
else()
    get_target_property(bundle ConvTurnRT SMTG_PLUGIN_PACKAGE_PATH)
endif()
set(resources "${bundle}/Contents/Resources")

function(ct_copy_resource target source destination)
    get_filename_component(directory "${destination}" DIRECTORY)
    if(NOT APPLE)
        # Resource-only edits must propagate even on Visual Studio, where
        # LINK_DEPENDS cannot trigger a relink.
        add_custom_command(OUTPUT "${destination}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${directory}"
            COMMAND ${CMAKE_COMMAND} -E copy "${source}" "${destination}"
            DEPENDS "${source}" VERBATIM)
        set_property(TARGET ${target} APPEND PROPERTY CT_RESOURCES "${destination}")
        return()
    endif()
    # On macOS copy before signing, including when only a notice changes.
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${source}")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${directory}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${source}" "${destination}"
        VERBATIM)
endfunction()

function(ct_bundle_notices target directory)
    foreach(file IN ITEMS LICENSE LICENSING.md TRADEMARKS.md)
        ct_copy_resource(${target} "${CMAKE_CURRENT_SOURCE_DIR}/../../${file}" "${directory}/${file}")
    endforeach()
    ct_copy_resource(${target} "${sdk_root}/LICENSE.txt" "${directory}/Steinberg-LICENSE.txt")
endfunction()

ct_bundle_notices(ConvTurnRT "${resources}")
include(editor/targets.cmake)
if(NOT APPLE)
    get_target_property(outputs ConvTurnRT CT_RESOURCES)
    add_custom_target(ct_vst_resources DEPENDS ${outputs})
    add_dependencies(ConvTurnRT ct_vst_resources)
endif()

# Generate the manifest only when the build machine can execute the plug-in.
# On macOS the module must be signed both before loading and after writing.
function(ct_sign target)
    if(APPLE)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND /usr/bin/codesign --force --sign - "$<TARGET_BUNDLE_DIR:${target}>" VERBATIM)
    endif()
endfunction()
if(NOT CMAKE_CROSSCOMPILING)
    ct_sign(ConvTurnRT)
    add_dependencies(ConvTurnRT moduleinfotool)
    add_custom_command(TARGET ConvTurnRT POST_BUILD
        COMMAND $<TARGET_FILE:moduleinfotool> -create -version ${PROJECT_VERSION}
                -path "${bundle}" -output "${resources}/moduleinfo.json"
        VERBATIM)
endif()
ct_sign(ConvTurnRT)

# Opt-in headless host. Use the SDK's module loader for the target OS.
if(APPLE)
    set(loader module_mac.mm)
elseif(WIN32)
    set(loader module_win32.cpp)
else()
    set(loader module_linux.cpp)
endif()
add_executable(ct_vst_host EXCLUDE_FROM_ALL host.cpp
    "${sdk_root}/public.sdk/source/common/memorystream.cpp"
    "${sdk_root}/public.sdk/source/vst/hosting/${loader}")
add_dependencies(ct_vst_host ConvTurnRT)
target_link_libraries(ct_vst_host PRIVATE convturn sdk_hosting)
ct_precise_math(ct_vst_host)
if(APPLE)
    target_link_libraries(ct_vst_host PRIVATE "-framework Cocoa")
    target_compile_options(ct_vst_host PRIVATE "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>")
elseif(WIN32)
    target_compile_definitions(ct_vst_host PRIVATE NOMINMAX)
endif()
