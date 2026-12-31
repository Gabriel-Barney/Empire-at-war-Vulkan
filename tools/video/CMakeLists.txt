# framegrab: still frames from a video (Media Foundation) as PNGs, for comparing a retail capture with a port shot.
# Windows only; the PNG writer is engine/render's (alamo_render).
if(NOT WIN32)
  return()
endif()
add_executable(framegrab framegrab.cpp)
target_link_libraries(framegrab PRIVATE alamo_render alamo_engine_flags mfplat mfreadwrite mfuuid propsys ole32)
# bikframes: decoded frames of a Bink movie (the engine's decoder) as PNGs with their alpha.
add_executable(bikframes bikframes.cpp)
target_link_libraries(bikframes PRIVATE alamo_video alamo_render alamo_engine_flags)

add_executable(ab_tool ab_tool.cpp ab_capture.cpp ab_diff.cpp)
target_link_libraries(ab_tool PRIVATE alamo_engine_flags alamo_assets alamo_render alamo_core d3d11 dxgi user32 gdi32 dwmapi)
if(ALAMO_LINT_PYTHON)
  add_custom_target(alamo_ab_tool_tests DEPENDS ab_tool)
  add_test(NAME alamo_ab_tool_tests
           COMMAND ${ALAMO_LINT_PYTHON} -I ${CMAKE_CURRENT_SOURCE_DIR}/test_ab_tool.py $<TARGET_FILE:ab_tool>)
endif()
