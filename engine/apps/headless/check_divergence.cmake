# Check both comparisons, then change one object on the reloaded side.
file(MAKE_DIRECTORY "${OUT}")
# A requested diagnosis cannot succeed without running the comparison.
execute_process(COMMAND "${HOST}" --save-session skirmish --campaign foc
                        --save-at 30 "${OUT}/missing.alsv" --divergence "${OUT}/missing"
                RESULT_VARIABLE missing)
if(missing EQUAL 0)
  message(FATAL_ERROR "Missing game data reported a successful comparison")
endif()
set(save --save-session synthetic --save-at 30 "${OUT}/start.alsv" --ticks 12 --workers 0 --divergence "${OUT}/save")
execute_process(COMMAND "${HOST}" ${save} --golden "${OUT}/absent.crc" RESULT_VARIABLE mixed ERROR_QUIET)
if(NOT mixed EQUAL 2)
  message(FATAL_ERROR "Combining divergence and golden checks must fail at argument parsing")
endif()
execute_process(COMMAND "${HOST}" ${save} COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${HOST}" --load "${OUT}/start.alsv" --ticks 12 --workers 0 --against-workers 4
                        --divergence "${OUT}/workers" COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${HOST}" ${save} --test-inject-health RESULT_VARIABLE result OUTPUT_VARIABLE report)
if(NOT result EQUAL 1 OR NOT report MATCHES "tick 31: system 'objects'" OR NOT report MATCHES "object 1 health: 100 -> 101")
  message(FATAL_ERROR "Missing object and field in divergence report: ${report}")
endif()
foreach(side left right)
  file(READ "${OUT}/save.${side}.txt" dump)
  if(NOT dump MATCHES "object [0-9]+ .*health=")
    message(FATAL_ERROR "Missing object health in ${side} dump")
  endif()
endforeach()
