# Render stand-ins: drivers that only the alamo_render tool and the render tests use, kept out of the libraries the
# game links (alamo_render_sim, alamo_render_galactic, alamo_render_anim).
#   render::SimSession       (sim_session.hpp)                  tactical map driven as sim::run_map does it
#   render::GalacticSession  (galactic/galactic_session.hpp)    galactic campaign + GalacticOrders (the render -> commands edge)
#   render::SimAnimDriver    (anim/sim_anim_driver.hpp)         snapshot-fed fallback visual driver (--no-sim-anim)
# Each part is built when the library it sits on exists. alamo_render_sim and alamo_render_galactic are created by
# deferred calls, so this one is deferred too and registered after theirs (engine/render/CMakeLists.txt adds this
# directory last). Nothing the game links may link this library.
function(alamo_render_add_stand_in_targets)
  set(_dir ${CMAKE_CURRENT_FUNCTION_LIST_DIR})
  set(_srcs)
  set(_libs)
  if(TARGET alamo_render_sim)
    list(APPEND _srcs ${_dir}/src/sim_session.cpp)
    list(APPEND _libs alamo_render_sim alamo_sim)
  endif()
  if(TARGET alamo_render_galactic)
    list(APPEND _srcs ${_dir}/src/galactic_session.cpp)
    list(APPEND _libs alamo_render_galactic)
  endif()
  if(TARGET alamo_render_anim)
    list(APPEND _srcs ${_dir}/src/sim_anim_driver.cpp)
    list(APPEND _libs alamo_render_anim)
  endif()
  if(NOT _srcs)
    message(STATUS "alamo_render_stand_ins: no render sim, galactic or anim library configured; skipped")
    return()
  endif()
  add_library(alamo_render_stand_ins STATIC ${_srcs})
  target_include_directories(alamo_render_stand_ins PUBLIC ${_dir}/include)
  target_link_libraries(alamo_render_stand_ins PUBLIC ${_libs} PRIVATE alamo_engine_flags)

  # The tool and the tests that drive a session or the fallback anim driver.
  foreach(_t alamo_render_app alamo_render_sim_tests alamo_render_r5_tests alamo_render_galactic_tests
             alamo_render_anim_tests alamo_render_particles_tests)
    if(TARGET ${_t})
      target_link_libraries(${_t} PRIVATE alamo_render_stand_ins)
    endif()
  endforeach()
  alamo_register_deferred_pch_targets(alamo_render_stand_ins)
endfunction()
cmake_language(DEFER DIRECTORY ${PROJECT_SOURCE_DIR} CALL alamo_render_add_stand_in_targets)
