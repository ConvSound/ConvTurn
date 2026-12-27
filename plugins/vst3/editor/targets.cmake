# Switching the editor in an existing build must also update the bundle
# before moduleinfotool scans its snapshots. Only touch files we package.
function(ct_editor_resource enabled source name)
    if(enabled)
        ct_copy_resource(ConvTurnRT "${source}" "${resources}/${name}")
    else()
        set(unused_resources ${unused_resources} "${resources}/${name}" PARENT_SCOPE)
    endif()
endfunction()

set(unused_resources)
set(art_dir "${CMAKE_CURRENT_LIST_DIR}/art")
set(snapshots "${art_dir}/Snapshots")
set(ct_appkit OFF)
if(CT_EDITOR AND ct_native_mac)
    set(ct_appkit ON)
    target_sources(ConvTurnRT PRIVATE editor/Editor.mm editor/Panel.mm)
    target_link_libraries(ConvTurnRT PRIVATE "-framework Cocoa")
    target_compile_options(ConvTurnRT PRIVATE "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc;-Wall;-Wextra>")
    set_target_properties(ConvTurnRT PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED YES)
endif()
foreach(mark IN ITEMS ConvTurn ConvTurn-Light ConvSound-Studio ConvSound-Studio-Light)
    ct_editor_resource("${ct_appkit}" "${art_dir}/${mark}.svg" "${mark}.svg")
endforeach()

include("${CMAKE_CURRENT_LIST_DIR}/vstgui/targets.cmake")
set(snapshot_id "0A8AAEE2205E4374B9DE919C5E771457")
foreach(scale IN ITEMS "" "_2.0x")
    set(png "${snapshot_id}_snapshot${scale}.png")
    ct_editor_resource("${CT_EDITOR}" "${snapshots}/${png}" "Snapshots/${png}")
endforeach()
if(unused_resources)
    add_custom_command(TARGET ConvTurnRT POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E rm -f ${unused_resources} VERBATIM)
endif()

if(NOT CT_EDITOR)
    return()
endif()
target_sources(ConvTurnRT PRIVATE editor/Controller.cpp)

if(NOT APPLE)
    return()
endif()

# The local preview opens the exact neighbouring VST3. Do not embed a
# second copy or register it in a system/user plug-in search directory.
set(preview_icon "${art_dir}/Preview.icns")
set_source_files_properties("${preview_icon}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
add_executable(ct_editor_host MACOSX_BUNDLE EXCLUDE_FROM_ALL editor_host.mm "${preview_icon}"
    "${sdk_root}/public.sdk/source/common/memorystream.cpp"
    "${sdk_root}/public.sdk/source/vst/hosting/module_mac.mm")
set_target_properties(ct_editor_host PROPERTIES
    OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED YES
    OUTPUT_NAME "ConvTurn Preview"
    MACOSX_BUNDLE_BUNDLE_NAME "ConvTurn Preview"
    MACOSX_BUNDLE_GUI_IDENTIFIER "local.convsound.convturnrt.preview"
    MACOSX_BUNDLE_ICON_FILE "Preview.icns"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_link_libraries(ct_editor_host PRIVATE sdk_hosting convturn "-framework Cocoa" "-framework QuartzCore")
ct_precise_math(ct_editor_host)
if(ct_native_mac)
    target_compile_definitions(ct_editor_host PRIVATE CT_APPKIT_EDITOR=1)
endif()
target_compile_options(ct_editor_host PRIVATE "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>")
set_property(TARGET ct_editor_host APPEND PROPERTY LINK_DEPENDS "${preview_icon}")
add_dependencies(ct_editor_host ConvTurnRT)
target_compile_definitions(ct_editor_host PRIVATE CT_CONFIGURATION="$<CONFIG>")
ct_bundle_notices(ct_editor_host "$<TARGET_BUNDLE_DIR:ct_editor_host>/Contents/Resources")
add_custom_command(TARGET ct_editor_host POST_BUILD
    COMMAND /usr/bin/codesign --force --sign - "$<TARGET_BUNDLE_DIR:ct_editor_host>" VERBATIM)
