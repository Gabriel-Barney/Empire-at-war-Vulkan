# ctest driver of alamo_headless_sweep (#1668, sweep_run.hpp). -D EXE, OUT (a folder).
# 1. The synthetic sweep at 0 and 4 workers writes the same alamo.sweep document.
# 2. The document lists every synthetic type; the planted SWP_Dud_Frigate fails "fired" for its only weapon and "damage",
#    SWP_Stalled_Frigate (too slow) fails "moved" and "stuck", the as slow SWP_Spawner_Dummy is classed "self_destruct",
#    "unarmed", "untargetable" and skips those checks, SWP_Misread_Corvette (its Max_Speed read at half, #1866) fails
#    "speed", SWP_Misread_Turbo_Corvette (its TURBO's bonus and duration read at half, #1867) fails "ability_effect" and
#    "ability_duration"; the other types fail nothing, so every measured value of theirs (SWP_Turbo_Corvette's TURBO
#    included) is within its data. Shots pass through SWP_Ghost_Corvette, which deals its damage to the plain SWP_Frigate;
#    SWP_Warded_Corvette dies once its INVULNERABILITY has run out; SWP_Assignment (no space behaviour, not selectable) is
#    "galactic" and its refused DEFEND no failure; SWP_Squadron fields its two ships. SWP_Carrier kills fighters the target
#    group launched, which take twice the damage: their multiplier counts although they are no targets and died in the tick.
# 3. A run that ends while SWP_Corvette is fielded (--sweep-exit-at, as a crash) and its --sweep-resume give a document
#    with SWP_Corvette failed "crash" and the types after it swept.
# 4. #1858: the scripted-object sweep (--sweep-scripts) at 0 and 4 workers writes the same document; the planted
#    markers fail "lua" (SWP_Scoring_Reader's load while #1855 is open, SWP_Base_Error's Base_Definitions for both types
#    that share it, SWP_Resume_Error's first resume) and SWP_Clean fails nothing.
# 5. #1869: the synthetic story sweep (--sweep story-synthetic) at 0 and 4 workers writes the same document; every event
#    but SWP_Story_Disabled (an earlier event's reward disabled it) fires.
file(REMOVE_RECURSE "${OUT}")
file(MAKE_DIRECTORY "${OUT}")
foreach(_w 0 4)
  execute_process(COMMAND "${EXE}" --sweep synthetic --quiet --workers ${_w} --sweep-out "${OUT}/sweep_w${_w}.json"
                  RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "alamo_headless --sweep synthetic at ${_w} workers failed (exit ${_rc}):\n${_out}${_err}")
  endif()
  file(READ "${OUT}/sweep_w${_w}.json" _doc${_w})
endforeach()
if(NOT _doc0 STREQUAL _doc4)
  message(FATAL_ERROR "the sweep documents of 0 and 4 workers differ: ${OUT}")
endif()

string(JSON _schema GET "${_doc0}" schema)
if(NOT _schema STREQUAL "alamo.sweep")
  message(FATAL_ERROR "document schema is ${_schema}, not alamo.sweep")
endif()

# The key `key` (a list of strings) of `type` in `doc`'s list `entries` (default types), joined with ","; "missing" when
# the document does not list it.
function(list_of doc type key out)
  set(_entries types)
  if(ARGC GREATER 4)
    set(_entries "${ARGV4}")
  endif()
  string(JSON _n LENGTH "${doc}" ${_entries})
  math(EXPR _last "${_n} - 1")
  foreach(_i RANGE ${_last})
    string(JSON _t GET "${doc}" ${_entries} ${_i} type)
    if(_t STREQUAL type)
      string(JSON _k LENGTH "${doc}" ${_entries} ${_i} ${key})
      set(_list "")
      if(_k GREATER 0)
        math(EXPR _klast "${_k} - 1")
        foreach(_j RANGE ${_klast})
          string(JSON _f GET "${doc}" ${_entries} ${_i} ${key} ${_j})
          list(APPEND _list "${_f}")
        endforeach()
      endif()
      list(JOIN _list "," _joined)
      set(${out} "${_joined}" PARENT_SCOPE)
      return()
    endif()
  endforeach()
  set(${out} "missing" PARENT_SCOPE)
endfunction()

set(_expected "SWP_Frigate=" "SWP_Corvette=" "SWP_Dud_Frigate=fired:SWP_Dud_Frigate/HP_SWP_Dud,damage"
              "SWP_Misread_Corvette=speed" "SWP_Turbo_Corvette="
              "SWP_Misread_Turbo_Corvette=ability_effect:TURBO/SPEED,ability_duration:TURBO"
              "SWP_Stalled_Frigate=moved,stuck" "SWP_Spawner_Dummy="
              "SWP_Ghost_Corvette=" "SWP_Warded_Corvette=" "SWP_Assignment=" "SWP_Squadron=" "SWP_Carrier="
              "SWP_Choosy_Corvette=")
foreach(_pair ${_expected})
  string(FIND "${_pair}" "=" _eq)
  string(SUBSTRING "${_pair}" 0 ${_eq} _type)
  math(EXPR _rest "${_eq} + 1")
  string(SUBSTRING "${_pair}" ${_rest} -1 _want)
  list_of("${_doc0}" ${_type} failed _got)
  if(NOT _got STREQUAL _want)
    message(FATAL_ERROR "${_type}: failed invariants '${_got}', expected '${_want}'")
  endif()
endforeach()

foreach(_want "SWP_Spawner_Dummy|classes|self_destruct,unarmed,untargetable" "SWP_Spawner_Dummy|skipped|moved,stuck,fired,damage,destroyed"
              "SWP_Stalled_Frigate|classes|" "SWP_Stalled_Frigate|skipped|"
              "SWP_Assignment|classes|unarmed,galactic" "SWP_Assignment|skipped|fired,damage,ability")
  string(REPLACE "|" ";" _parts "${_want}")
  list(GET _parts 0 _type)
  list(GET _parts 1 _key)
  list(LENGTH _parts _np)
  set(_value "")
  if(_np GREATER 2)
    list(GET _parts 2 _value)
  endif()
  list_of("${_doc0}" ${_type} ${_key} _got)
  if(NOT _got STREQUAL _value)
    message(FATAL_ERROR "${_type}: ${_key} '${_got}', expected '${_value}'")
  endif()
endforeach()

# The value `key` of `type` in the sweep document; "missing" when the document does not list it.
function(value_of type key out)
  string(JSON _n LENGTH "${_doc0}" types)
  math(EXPR _last "${_n} - 1")
  set(_value "missing")
  foreach(_i RANGE ${_last})
    string(JSON _t GET "${_doc0}" types ${_i} type)
    if(_t STREQUAL type)
      string(JSON _value GET "${_doc0}" types ${_i} ${key})
    endif()
  endforeach()
  set(${out} "${_value}" PARENT_SCOPE)
endfunction()
foreach(_want "SWP_Ghost_Corvette|plain_target|SWP_Frigate" "SWP_Corvette|plain_target|" "SWP_Squadron|fielded|2"
              "SWP_Carrier|plain_target|" "SWP_Choosy_Corvette|plain_target|SWP_Frigate")
  string(REPLACE "|" ";" _parts "${_want}")
  list(GET _parts 0 _type)
  list(GET _parts 1 _key)
  list(GET _parts 2 _value)
  value_of(${_type} ${_key} _got)
  if(NOT _got STREQUAL _value)
    message(FATAL_ERROR "${_type}: ${_key} '${_got}', expected '${_value}'")
  endif()
endforeach()

execute_process(COMMAND "${EXE}" --sweep synthetic --quiet --sweep-out "${OUT}/crash.json" --sweep-exit-at SWP_Corvette
                RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
if(NOT _rc EQUAL 70 OR EXISTS "${OUT}/crash.json")
  message(FATAL_ERROR "--sweep-exit-at SWP_Corvette: exit ${_rc}, expected 70 and no document:\n${_out}${_err}")
endif()
execute_process(COMMAND "${EXE}" --sweep synthetic --quiet --sweep-out "${OUT}/crash.json" --sweep-resume
                RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
if(NOT _rc EQUAL 0)
  message(FATAL_ERROR "--sweep-resume failed (exit ${_rc}):\n${_out}${_err}")
endif()
file(READ "${OUT}/crash.json" _crash)
list(TRANSFORM _expected REPLACE "^SWP_Corvette=$" "SWP_Corvette=crash")
foreach(_pair ${_expected})
  string(FIND "${_pair}" "=" _eq)
  string(SUBSTRING "${_pair}" 0 ${_eq} _type)
  math(EXPR _rest "${_eq} + 1")
  string(SUBSTRING "${_pair}" ${_rest} -1 _want)
  list_of("${_crash}" ${_type} failed _got)
  if(NOT _got STREQUAL _want)
    message(FATAL_ERROR "after the resume, ${_type}: failed invariants '${_got}', expected '${_want}'")
  endif()
endforeach()
if(EXISTS "${OUT}/crash.json.progress")
  message(FATAL_ERROR "the finished sweep left its progress file")
endif()

foreach(_w 0 4)
  execute_process(COMMAND "${EXE}" --sweep synthetic --sweep-scripts --quiet --workers ${_w} --sweep-out "${OUT}/scripts_w${_w}.json"
                  RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "alamo_headless --sweep synthetic --sweep-scripts at ${_w} workers failed (exit ${_rc}):\n${_out}${_err}")
  endif()
  file(READ "${OUT}/scripts_w${_w}.json" _scripts${_w})
endforeach()
if(NOT _scripts0 STREQUAL _scripts4)
  message(FATAL_ERROR "the scripted-object sweep documents of 0 and 4 workers differ: ${OUT}")
endif()
foreach(_pair "SWP_Scoring_Reader=lua" "SWP_Base_Error_A=lua" "SWP_Base_Error_B=lua" "SWP_Resume_Error=lua" "SWP_Clean=")
  string(FIND "${_pair}" "=" _eq)
  string(SUBSTRING "${_pair}" 0 ${_eq} _type)
  math(EXPR _rest "${_eq} + 1")
  string(SUBSTRING "${_pair}" ${_rest} -1 _want)
  list_of("${_scripts0}" ${_type} failed _got scripts)
  if(NOT _got STREQUAL _want)
    message(FATAL_ERROR "scripted-object sweep, ${_type}: failed invariants '${_got}', expected '${_want}'")
  endif()
endforeach()
foreach(_w 0 4)
  execute_process(COMMAND "${EXE}" --sweep story-synthetic --quiet --workers ${_w} --sweep-out "${OUT}/story_w${_w}.json"
                  RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "alamo_headless --sweep story-synthetic at ${_w} workers failed (exit ${_rc}):\n${_out}${_err}")
  endif()
  file(READ "${OUT}/story_w${_w}.json" _story${_w})
endforeach()
if(NOT _story0 STREQUAL _story4)
  message(FATAL_ERROR "the story sweep documents of 0 and 4 workers differ: ${OUT}")
endif()
string(JSON _n LENGTH "${_story0}" events)
set(_not_fired "")
math(EXPR _last "${_n} - 1")
foreach(_i RANGE ${_last})
  string(JSON _fired GET "${_story0}" events ${_i} fired)
  if(NOT _fired)
    string(JSON _e GET "${_story0}" events ${_i} event)
    list(APPEND _not_fired "${_e}")
  endif()
endforeach()
if(NOT _n EQUAL 6 OR NOT _not_fired STREQUAL "SWP_Story_Disabled")
  message(FATAL_ERROR "story sweep: ${_n} events, not fired '${_not_fired}'; expected 6 and 'SWP_Story_Disabled'")
endif()
message(STATUS "alamo_headless --sweep: 0 / 4 workers identical, planted dud and stalled ship found, spawner dummy classed, crash attributed, planted script errors found, synthetic story swept")
