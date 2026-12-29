# S1 - game object model: GameObjectType database (every XML element kept, schema from
# docs/re/xml_field_tables.md, field coverage report), typed/merged type view (legacy docs/re/OBJECT_TYPES.md),
# entity ids + SoA object store (legacy docs/re/OBJECT_RUNTIME.md).
add_library(alamo_objects STATIC
  src/field_schema.cpp
  src/object_types.cpp
  src/coverage.cpp
  src/behaviors.cpp
  src/type_fields.cpp
  src/enums.cpp
  src/game_object_types.cpp
  src/object_store.cpp
  # tag ledger (generated/tag_ledger.inc from tools/gen_tag_ledger.py; read by the load report).
  src/tag_ledger.cpp
  src/ability_element.cpp
)
add_library(alamo::objects ALIAS alamo_objects)
target_include_directories(alamo_objects PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(alamo_objects PUBLIC alamo_data alamo_core alamo_engine_flags)

add_executable(alamo_objects_tests tests/test_objects.cpp)
target_link_libraries(alamo_objects_tests PRIVATE alamo_objects Threads::Threads alamo_test_support)
# Coverage reports for real data go to the entry's artifact folder (alamo::test::artifact_dir(); the test prints the path).
# Real installs keep their XML in MEGs: mount them through the VFS, as alamo_headless does.
if(TARGET alamo_vfs)
  target_link_libraries(alamo_objects_tests PRIVATE alamo_vfs)
  target_compile_definitions(alamo_objects_tests PRIVATE ALAMO_OBJECTS_HAVE_VFS=1)
endif()
# The ModelAnimType converter is injected (GameObjectTypes::build's AnimTypeLookup): alamo_anim links
# alamo_objects, so only the TEST links alamo_anim, to check the real table. alamo_anim is configured
# after this folder, hence the generator expressions.
target_link_libraries(alamo_objects_tests PRIVATE $<TARGET_NAME_IF_EXISTS:alamo_anim>)
target_compile_definitions(alamo_objects_tests PRIVATE $<$<TARGET_EXISTS:alamo_anim>:ALAMO_OBJECTS_HAVE_ANIM=1>)
add_test(NAME alamo_objects_tests COMMAND alamo_objects_tests)

# The questions about a type that several systems ask (game_object_types.hpp), over synthetic types.
add_executable(alamo_objects_type_facts_tests tests/test_type_facts.cpp)
target_link_libraries(alamo_objects_type_facts_tests PRIVATE alamo_objects alamo_test_support)
add_test(NAME alamo_objects_type_facts_tests COMMAND alamo_objects_type_facts_tests)
set_tests_properties(alamo_objects_type_facts_tests PROPERTIES TIMEOUT 60)

# the tag ledger's lookup, and the ledger lint (tools/lint/check_tag_ledger.py: tag_ledger.inc and the
# Lua binding table's effect column match the code); it runs as the ctest entry alamo_objects_tag_ledger_lint.
add_executable(alamo_objects_tag_ledger_tests tests/test_tag_ledger.cpp)
target_link_libraries(alamo_objects_tag_ledger_tests PRIVATE alamo_objects alamo_test_support)
add_test(NAME alamo_objects_tag_ledger_tests COMMAND alamo_objects_tag_ledger_tests)
set_tests_properties(alamo_objects_tag_ledger_tests PROPERTIES TIMEOUT 60)
find_program(ALAMO_LINT_PYTHON NAMES python PATHS ${PROJECT_SOURCE_DIR}/toolchain/venv/Scripts NO_DEFAULT_PATH)
find_program(ALAMO_LINT_PYTHON NAMES python python3)
if(ALAMO_LINT_PYTHON)
  add_test(NAME alamo_objects_tag_ledger_lint
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_tag_ledger.py)
  add_test(NAME alamo_objects_tag_ledger_lint_selftest
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_tag_ledger.py --selftest)
  set_tests_properties(alamo_objects_tag_ledger_lint alamo_objects_tag_ledger_lint_selftest PROPERTIES TIMEOUT 120)
  # retail reader sites of the descriptor fields (docs/re/field_reader_sites.tsv, generated from the Ghidra export by
  # tools/gen_reader_sites.py; docs/MODS.md "Audit"): the rules on a hand-made disassembly, and the committed table
  # still matching the descriptor rows.
  add_test(NAME alamo_objects_reader_sites_selftest
           COMMAND ${ALAMO_LINT_PYTHON} -I ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_reader_sites.py --selftest)
  add_test(NAME alamo_objects_reader_sites_check
           COMMAND ${ALAMO_LINT_PYTHON} -I ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_reader_sites.py --check)
  set_tests_properties(alamo_objects_reader_sites_selftest alamo_objects_reader_sites_check PROPERTIES TIMEOUT 60)
  # string tag reads in sim code may only go down (tools/lint/tag_reads_baseline.txt; read through type_tags.hpp)
  add_test(NAME alamo_objects_tag_reads_lint COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_tag_reads.py)
  add_test(NAME alamo_objects_tag_reads_lint_selftest
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_tag_reads.py --selftest)
  set_tests_properties(alamo_objects_tag_reads_lint alamo_objects_tag_reads_lint_selftest PROPERTIES TIMEOUT 60)
endif()
