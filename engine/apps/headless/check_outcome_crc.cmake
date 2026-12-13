# Stop off the 64-tick checkpoint so a stale final CRC cannot pass.
function(skirmish_crc result)
  execute_process(COMMAND "${EXE}" --skirmish-ai synthetic --ticks 257 --workers 0 --quiet ${ARGN}
                  OUTPUT_VARIABLE output COMMAND_ERROR_IS_FATAL ANY)
  if(NOT output MATCHES "257 ticks .*final CRC ([0-9a-f]+)")
    message(FATAL_ERROR "Missing skirmish result: ${output}")
  endif()
  set(${result} "${CMAKE_MATCH_1}" PARENT_SCOPE)
endfunction()

set(log_dir "${CMAKE_CURRENT_BINARY_DIR}/outcome_crc")
file(MAKE_DIRECTORY "${log_dir}")
file(REMOVE "${log_dir}/reference.crc" "${log_dir}/outcome.crc")
skirmish_crc(reference --crc-out "${log_dir}/reference.crc")
skirmish_crc(outcome --outcome-crc)
skirmish_crc(saved --outcome-crc --crc-out "${log_dir}/outcome.crc")
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${log_dir}/reference.crc" "${log_dir}/outcome.crc"
                COMMAND_ERROR_IS_FATAL ANY)
if(NOT reference STREQUAL outcome)
  message(FATAL_ERROR "Outcome CRC ${outcome} differs from every-tick CRC ${reference}")
endif()
