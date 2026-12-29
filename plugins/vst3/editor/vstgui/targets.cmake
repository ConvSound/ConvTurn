set(gui_dir "${sdk_root}/vstgui4")
set(stb_notice "${CMAKE_CURRENT_BINARY_DIR}/stb_textedit-LICENSE.txt")
ct_editor_resource("${ct_vstgui}" "${gui_dir}/LICENSE" "VSTGUI-LICENSE.txt")
ct_editor_resource("${ct_vstgui}" "${gui_dir}/vstgui/thirdparty/miniz/LICENSE" "miniz-LICENSE.txt")
ct_editor_resource("${ct_vstgui}" "${gui_dir}/vstgui/thirdparty/rapidjson/license.txt" "RapidJSON-LICENSE.txt")
ct_editor_resource("${ct_vstgui}" "${stb_notice}" "stb_textedit-LICENSE.txt")
if(NOT ct_vstgui)
    return()
endif()

set(snapshots "${CMAKE_CURRENT_LIST_DIR}/Snapshots")
# Keep the SDK adapter and plug-in headers consistent with the JSON-only
# VSTGUI library configured in plugins/vst3/CMakeLists.txt.
target_compile_definitions(vstgui_support PUBLIC VSTGUI_ENABLE_XML_PARSER=0)
target_sources(ConvTurnRT PRIVATE editor/vstgui/Editor.cpp editor/vstgui/Panel.cpp)
if(APPLE)
    target_sources(ConvTurnRT PRIVATE editor/vstgui/ClickInterval.mm)
endif()
target_link_libraries(ConvTurnRT PRIVATE vstgui_support)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # VSTGUI keeps its Wayland compile definition private.
    target_compile_definitions(ConvTurnRT PRIVATE CT_HAS_WAYLAND=$<BOOL:${SMTG_ENABLE_WAYLAND_SUPPORT}>)
endif()

# stb_textedit includes its notices at the end of the header.
set(stb_header "${gui_dir}/vstgui/thirdparty/stb_textedit.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${stb_header}")
file(READ "${stb_header}" stb)
string(FIND "${stb}" "This software is available under 2 licenses" offset)
if(offset LESS 0)
    message(FATAL_ERROR "Check the stb_textedit notices in the selected VSTGUI version.")
endif()
string(SUBSTRING "${stb}" ${offset} -1 notices)
file(CONFIGURE OUTPUT "${stb_notice}" CONTENT "@notices@" @ONLY)
