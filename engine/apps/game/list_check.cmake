# Compare the executable's document with the copy shipped in the launcher.
# stdout on Windows uses CRLF, whereas git stores the fixtures with LF.
execute_process(COMMAND "${GAME}" ${OPTION} --json OUTPUT_FILE "${OUT}" RESULT_VARIABLE rc ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "alamo_game ${OPTION} --json exited with ${rc}: ${err}")
endif()
execute_process(COMMAND ${CMAKE_COMMAND} -E compare_files --ignore-eol "${OUT}" "${EXPECTED}" RESULT_VARIABLE diff)
if(NOT diff EQUAL 0)
  message(FATAL_ERROR "${OPTION} differs from ${EXPECTED}: review ${OUT} and update the recorded copy")
endif()
message(STATUS "${OPTION}: same as ${EXPECTED}")
