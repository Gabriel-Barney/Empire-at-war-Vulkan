add_library(alamo_core STATIC
  src/hash.cpp
  src/json.cpp
  src/log.cpp
  src/diagnostics.cpp
  src/heartbeat.cpp
  src/file_provider.cpp
  src/galaxy.cpp
  # Q1 determinism harness: per-tick CRC registry, sim RNG, engine-owned math.
  src/sim_crc.cpp
  src/crc_dump.cpp
  src/bytes.cpp
  src/sim_rng.cpp
  src/dmath.cpp
  # N1: engine save files (header + named chunks), packed with the in-house LZ77 + Huffman codec.
  src/save_file.cpp
  src/compress.cpp
  # tick profiler (wall-clock data, never read by sim logic).
  src/profile.cpp
  # atomic whole-file replace for the tool / render caches (never read by sim logic).
  src/atomic_file.cpp
  # mod compatibility issue sink (docs/MODS.md "Fault containment and the no-abort rule"; diagnostics only, never read by sim logic).
  src/compat_issue.cpp
  src/type_remap.cpp  # #144: saved type indices read through a name map (Load anyway)
  src/run_coverage.cpp  # #1666: alamo_headless --audit-out counters (never read by sim logic)
)
if(ALAMO_DEV_TOOLS)
  target_sources(alamo_core PRIVATE src/visual_log.cpp)
endif()
add_library(alamo::core ALIAS alamo_core)
target_include_directories(alamo_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(alamo_core PUBLIC alamo_engine_flags Threads::Threads)
target_link_libraries(alamo_core PRIVATE shell32)  # #338: CommandLineToArgvW (host_fs.hpp host_command_line_utf8)

add_executable(alamo_core_unit_tests
  tests/test_core.cpp
  tests/test_sim_crc.cpp
  tests/test_save_file.cpp
  tests/test_atomic_file.cpp
  tests/test_compat_issue.cpp
  tests/test_dmath.cpp
  tests/test_profile.cpp
  tests/test_log.cpp
)
target_link_libraries(alamo_core_unit_tests PRIVATE alamo_core alamo_test_runner)

alamo_add_test_case(alamo_core_unit_tests alamo_core_tests)
set_tests_properties(alamo_core_tests PROPERTIES TIMEOUT 60)  # runs in < 1 s: a hang fails fast

# Q1: StateHasher / CrcRegistry / CrcLog compare / ByteWriter / SimRng.
alamo_add_test_case(alamo_core_unit_tests alamo_core_sim_tests)
set_tests_properties(alamo_core_sim_tests PROPERTIES TIMEOUT 60)

# N1: SaveFile container + ByteWriter/Reader save helpers.
alamo_add_test_case(alamo_core_unit_tests alamo_core_save_tests)
set_tests_properties(alamo_core_save_tests PROPERTIES TIMEOUT 60)

# write_file_atomic (temp file + rename) and its retry / failure results. Own temp dir per run.
alamo_add_test_case(alamo_core_unit_tests alamo_core_atomic_file_tests)
set_tests_properties(alamo_core_atomic_file_tests PROPERTIES TIMEOUT 60)

# IssueSink de-duplication, counts and index-order merge.
alamo_add_test_case(alamo_core_unit_tests alamo_core_compat_issue_tests)
set_tests_properties(alamo_core_compat_issue_tests PROPERTIES TIMEOUT 60)

# Q1: dmath accuracy vs the CRT. Not compared across commits (no stored digests; --write-golden <file> writes them).
alamo_add_test_case(alamo_core_unit_tests alamo_core_dmath_tests)
set_tests_properties(alamo_core_dmath_tests PROPERTIES TIMEOUT 120)

# profiler zones / laps / ring / report.
alamo_add_test_case(alamo_core_unit_tests alamo_core_profile_tests)
set_tests_properties(alamo_core_profile_tests PROPERTIES TIMEOUT 60)

alamo_add_test_case(alamo_core_unit_tests alamo_core_log_tests)
set_tests_properties(alamo_core_log_tests PROPERTIES TIMEOUT 60)

# no mod / faction name literals in engine/ sim code (tools/lint/check_mod_names.py, legacy docs/status/modc-audit.md). The
# self-test checks the lint against its fixture (tools/lint/fixture_mod_names). Python: the project venv first, as the
# golden checks. Without python these lints are not registered, and tools/test_suite.py fails a synthetic run because
# tests/required_synthetic.txt lists them.
find_program(ALAMO_LINT_PYTHON NAMES python PATHS ${PROJECT_SOURCE_DIR}/toolchain/venv/Scripts NO_DEFAULT_PATH)
find_program(ALAMO_LINT_PYTHON NAMES python python3)
if(ALAMO_LINT_PYTHON)
  add_test(NAME alamo_core_stderr_lint
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_stderr.py)
  add_test(NAME alamo_core_stderr_lint_selftest
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_stderr.py --selftest)
  set_tests_properties(alamo_core_stderr_lint alamo_core_stderr_lint_selftest PROPERTIES TIMEOUT 120)
  add_test(NAME alamo_core_maintainability_lint
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_maintainability.py)
  add_test(NAME alamo_core_maintainability_lint_selftest
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_maintainability.py --selftest)
  set_tests_properties(alamo_core_maintainability_lint alamo_core_maintainability_lint_selftest PROPERTIES TIMEOUT 120)
  # Q1: sim code does not call CRT transcendentals (use alamo/core/dmath.hpp; tools/lint/check_sim_math.py). The five
  # simulation lints (sim math, limits, mod names, tag reads, frame casts) take their scope from tests/simulation_paths.txt
  # through tools/lint/sim_scope.py, and keep the findings of tools/lint/sim_scope_baseline.txt (#801).
  add_test(NAME alamo_core_sim_math_lint
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_sim_math.py --root ${PROJECT_SOURCE_DIR})
  add_test(NAME alamo_core_sim_math_lint_selftest
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_sim_math.py --selftest)
  add_test(NAME alamo_core_sim_scope_selftest
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/sim_scope.py --selftest)
  set_tests_properties(alamo_core_sim_math_lint alamo_core_sim_math_lint_selftest alamo_core_sim_scope_selftest
                       PROPERTIES TIMEOUT 120)
  add_test(NAME alamo_core_mod_names_lint
           COMMAND ${ALAMO_LINT_PYTHON} ${PROJECT_SOURCE_DIR}/tools/lint/check_mod_names.py --engine ${PROJECT_SOURCE_DIR}/engine)
  add_test(NAME alamo_core_mod_names_lint_selftest
           COMMAND ${ALAMO_LINT_PYTHON} ${PROJECT_SOURCE_DIR}/tools/lint/check_mod_names.py --selftest)
  set_tests_properties(alamo_core_mod_names_lint alamo_core_mod_names_lint_selftest PROPERTIES TIMEOUT 120)
  # #45 t08: no new English literals in the swept HUD / menu files: MasterTextFile keys, port_text() or a [port-text: reason]
  # marker (tools/lint/check_ui_text.py; its SCOPE grows with each slice of the sweep).
  add_test(NAME alamo_core_ui_text_lint
           COMMAND ${ALAMO_LINT_PYTHON} ${PROJECT_SOURCE_DIR}/tools/lint/check_ui_text.py --engine ${PROJECT_SOURCE_DIR}/engine)
  add_test(NAME alamo_core_ui_text_lint_selftest
           COMMAND ${ALAMO_LINT_PYTHON} ${PROJECT_SOURCE_DIR}/tools/lint/check_ui_text.py --selftest)
  set_tests_properties(alamo_core_ui_text_lint alamo_core_ui_text_lint_selftest PROPERTIES TIMEOUT 120)
  # every integer limit in sim code carries a // limit: retail|data|dynamic|guard tag (tools/lint/check_limits.py,
  # docs/MODS.md "Limits policy").
  add_test(NAME alamo_core_limits_lint
           COMMAND ${ALAMO_LINT_PYTHON} ${PROJECT_SOURCE_DIR}/tools/lint/check_limits.py --engine ${PROJECT_SOURCE_DIR}/engine)
  add_test(NAME alamo_core_limits_lint_selftest
           COMMAND ${ALAMO_LINT_PYTHON} ${PROJECT_SOURCE_DIR}/tools/lint/check_limits.py --selftest)
  set_tests_properties(alamo_core_limits_lint alamo_core_limits_lint_selftest PROPERTIES TIMEOUT 120)
  # no Vfs::mod_dirs() call outside engine/vfs, no modinfo.json reader outside the mod catalog, no removed shim
  # name (tools/lint/check_mod_system.py, docs/MODS.md "File resolution order").
  add_test(NAME alamo_core_mod_system_lint
           COMMAND ${ALAMO_LINT_PYTHON} ${PROJECT_SOURCE_DIR}/tools/lint/check_mod_system.py --root ${PROJECT_SOURCE_DIR})
  add_test(NAME alamo_core_mod_system_lint_selftest
           COMMAND ${ALAMO_LINT_PYTHON} ${PROJECT_SOURCE_DIR}/tools/lint/check_mod_system.py --selftest)
  set_tests_properties(alamo_core_mod_system_lint alamo_core_mod_system_lint_selftest PROPERTIES TIMEOUT 120)
  # Doc references: every cited docs/...md exists or is listed in docs/LEGACY_DOCS.md (tools/lint/check_doc_refs.py).
  add_test(NAME alamo_core_doc_refs_lint
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_doc_refs.py --root ${PROJECT_SOURCE_DIR})
  add_test(NAME alamo_core_doc_refs_lint_selftest
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_doc_refs.py --selftest)
  # The dev.cmd implementation's own unit tests (diagnostic extraction, presets, argument handling).
  add_test(NAME alamo_dev_selftest COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/dev.py selftest)
  add_test(NAME alamo_ab_selftest
           COMMAND ${CMAKE_COMMAND} -E env "ALAMO_AB_TOOL=$<TARGET_FILE:ab_tool>"
                   ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/ab.py selftest)
  # dev.cmd build-report's .ninja_log reading: runs, steps with several outputs, the summary (tools/build_report.py).
  add_test(NAME alamo_build_report_selftest
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/build_report.py selftest)
  # Project skills: .claude/skills and .agents/skills match workflow/skills, their metadata parses, every skill
  # reference resolves and no name is taken twice (tools/skills.py; docs/GROUND_UP_WORKFLOW_DESIGN.md).
  add_test(NAME alamo_skills_check COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/skills.py check)
  add_test(NAME alamo_skills_selftest COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/skills.py selftest)
  # The Claude Code hooks in .claude/settings.json: the generated-skill guard and the regenerate step
  # (tools/claude_hooks.py).
  add_test(NAME alamo_claude_hooks_selftest
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/claude_hooks.py selftest)
  # Every engine file that registers a CrcRegistry system or installs a SimHost command hook is simulation code by
  # tests/simulation_paths.txt (tools/lint/check_simulation_paths.py, #796; docs/SIMULATION.md "Declared behaviour changes").
  add_test(NAME alamo_core_simulation_paths_lint
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_simulation_paths.py --root ${PROJECT_SOURCE_DIR})
  add_test(NAME alamo_core_simulation_paths_lint_selftest
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_simulation_paths.py --selftest)
  set_tests_properties(alamo_core_simulation_paths_lint alamo_core_simulation_paths_lint_selftest PROPERTIES TIMEOUT 120)
  # The landing gate's path classification and verdict (tools/landing_gate.py; .github/workflows/landing.yml).
  add_test(NAME alamo_landing_gate_selftest COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/landing_gate.py selftest)
  # dev.cmd land's merge conditions (tools/land.py; docs/DEVELOPMENT.md "Automatic landing").
  add_test(NAME alamo_land_selftest COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/land.py selftest)
  add_test(NAME alamo_pr_cache_selftest COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/pr_cache.py selftest)
  add_test(NAME alamo_prune_slim_selftest COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/toolchain/prune_slim.py selftest)
  # The nightly analyze check's baseline comparison and the nightly record (tools/analyze.py,
  # tools/nightly_record.py; .github/workflows/nightly.yml).
  add_test(NAME alamo_analyze_selftest
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/analyze.py selftest)
  add_test(NAME alamo_nightly_record_selftest
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/nightly_record.py selftest)
  # The roadmap chart checks and its issue-body format (tools/roadmap_flow.py; docs/DEVELOPMENT.md "Roadmap").
  add_test(NAME alamo_roadmap_flow_selftest
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/roadmap_flow.py selftest)
  # The exact-package smoke test's checksum and manifest verification (tools/package_smoke.py;
  # docs/DEVELOPMENT.md "Internal packages").
  add_test(NAME alamo_package_smoke_selftest
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/package_smoke.py selftest)
  # The worktree pool: unsaved work is never switched, the toolchain is joined, only merged worktrees are listed as
  # deletable (tools/worktree_pool.py; docs/DEVELOPMENT.md "Worktree pool").
  add_test(NAME alamo_worktree_pool_selftest
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/worktree_pool.py selftest)
  set_tests_properties(alamo_ab_selftest alamo_dev_selftest alamo_landing_gate_selftest alamo_land_selftest alamo_pr_cache_selftest alamo_prune_slim_selftest alamo_skills_check alamo_skills_selftest
                       alamo_claude_hooks_selftest
                       alamo_analyze_selftest alamo_nightly_record_selftest
                       alamo_roadmap_flow_selftest alamo_package_smoke_selftest PROPERTIES TIMEOUT 120)
  # Machine-wide test slots: a second job waits for the holder, names it, and gets the slot when the holder exits or
  # crashes (tools/test_slots.py; docs/DEVELOPMENT.md "Test slots"). It uses its own slot folder, not the machine's.
  add_test(NAME alamo_test_slots_selftest COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/test_slots.py selftest)
  # Two real dev.cmd suite runs started at once on one build tree (tests/fixtures/test_slots): one waits and names
  # the other, and each keeps its own temp folder, report and log.
  add_test(NAME alamo_test_slots_concurrent
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/test_slots.py concurrent)
  set_tests_properties(alamo_test_slots_selftest alamo_test_slots_concurrent alamo_worktree_pool_selftest PROPERTIES TIMEOUT 300)
  set_tests_properties(alamo_test_slots_concurrent PROPERTIES COST 11)
  # The suite runner's own checks (suite labels, retry policy, skip reasons, the report table).
  add_test(NAME alamo_test_suite_selftest COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/test_suite.py --selftest)
  # Cross-platform source-lint runner parity and unit checks (tools/source_lints.py; tests/source_lints.txt).
  add_test(NAME alamo_source_lints_selftest COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/source_lints.py --selftest)
  set_tests_properties(alamo_source_lints_selftest PROPERTIES TIMEOUT 60)
  # Injected failures fail at the intended point (tools/injected_failures.py; tests/fixtures/injected_failures): a
  # compile error fails dev.cmd at the build step with the compiler's diagnostic, a wrong result fails the suite run.
  add_test(NAME alamo_injected_compile_failure
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/injected_failures.py compile)
  set_tests_properties(alamo_injected_compile_failure PROPERTIES COST 8)
  add_test(NAME alamo_injected_wrong_result
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/injected_failures.py wrong-result)
  # A quarantined wrong result is reported and passes until its entry expires, then fails (tests/quarantine.txt).
  add_test(NAME alamo_injected_quarantine
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/injected_failures.py quarantine)
  # Failed attempts keep their engine logs and crash reports, passed ones do not.
  add_test(NAME alamo_injected_evidence
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/injected_failures.py evidence)
  set_tests_properties(alamo_test_suite_selftest PROPERTIES TIMEOUT 120)
  set_tests_properties(alamo_injected_compile_failure alamo_injected_wrong_result alamo_injected_quarantine
                       alamo_injected_evidence PROPERTIES TIMEOUT 300)
  set_tests_properties(alamo_core_doc_refs_lint alamo_core_doc_refs_lint_selftest PROPERTIES TIMEOUT 120)
  # sim code turns data-driven seconds into frame counts only through alamo/core/frames.hpp (no plain
  # static_cast of seconds x FPS to an integer outside engine/core; tools/lint/check_frame_casts.py).
  add_test(NAME alamo_core_frame_casts_lint
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_frame_casts.py --root ${PROJECT_SOURCE_DIR})
  add_test(NAME alamo_core_frame_casts_lint_selftest
           COMMAND ${ALAMO_LINT_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/lint/check_frame_casts.py --selftest)
  set_tests_properties(alamo_core_frame_casts_lint alamo_core_frame_casts_lint_selftest PROPERTIES TIMEOUT 120)
else()
  message(WARNING "python not found: the lint tests (alamo_core_mod_names_lint, ...) are not registered; dev.cmd suite "
                  "synthetic will report them missing. Run toolchain\\2_setup.cmd to create toolchain\\venv.")
endif()

