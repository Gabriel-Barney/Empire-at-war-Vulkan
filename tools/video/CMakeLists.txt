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
