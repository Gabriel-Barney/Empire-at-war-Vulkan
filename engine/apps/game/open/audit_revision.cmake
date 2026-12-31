# Use the committed tree so a squash of a tested tree has the same identity. Source archives may have no Git metadata.
execute_process(COMMAND git rev-parse --verify "HEAD^{tree}" OUTPUT_VARIABLE tree
                OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT tree MATCHES "^[0-9a-f]+$")
  set(tree "")
endif()
file(CONFIGURE OUTPUT "${OUT}" CONTENT "constexpr const char* kAuditRevision = \"@tree@\";\n" @ONLY)
