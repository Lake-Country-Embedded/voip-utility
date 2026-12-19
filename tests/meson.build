# Unit tests (Unity framework, run via `meson test`).
# These cover the pure-logic modules only — no PJSIP / no live SIP server —
# so they build and run on any host.

# Unity comes from subprojects/unity.wrap (offline, like cjson).
unity_dep = dependency('unity', fallback : ['unity', 'unity_dep'])

# Dependencies needed by the modules under test.
test_deps = [
  cjson_dep,
  fftw_dep,
  m_dep,
  threads_dep,
]

# Pure modules under test, compiled once into a helper library.
test_lib_sources = [
  '../src/util/error.c',
  '../src/util/log.c',
  '../src/util/time_util.c',
  '../src/util/json_output.c',
  '../src/config/config.c',
  '../src/audio/analyzer.c',
  '../src/audio/beep_detector.c',
  '../src/audio/dtmf_detector.c',
  '../src/audio/recorder.c',
  '../src/test/test_parser.c',
  '../src/test/condition_eval.c',
  '../src/core/event_bus.c',
  '../src/core/media_tap.c',
]

test_lib = static_library(
  'vu_test_lib',
  test_lib_sources,
  include_directories : inc,        # root/src, inherited from parent meson.build
  dependencies : test_deps,
)

test_inc = [inc, include_directories('unit')]

# One executable + test() per unit-test translation unit.
unit_tests = [
  'test_analyzer',
  'test_analyzer_file',
  'test_beep_detector',
  'test_condition_eval',
  'test_dtmf_detector',
  'test_config',
  'test_event_bus',
  'test_media_tap',
  'test_test_parser',
]

foreach t : unit_tests
  exe = executable(
    t,
    'unit/' + t + '.c',
    include_directories : test_inc,
    link_with : test_lib,
    dependencies : [unity_dep] + test_deps,
  )
  test(t, exe)
endforeach

# CLI test for the `analyze` subcommand: generates WAVs at runtime and drives
# the actual built binary (no committed audio, no PBX). Needs the binary path
# and must build after it.
analyze_cli = executable(
  'test_analyze_cli',
  'unit/test_analyze_cli.c',
  include_directories : test_inc,
  dependencies : [unity_dep, m_dep],
)
test('test_analyze_cli', analyze_cli,
  env : ['VU_BIN=' + voip_utility.full_path()],
  depends : voip_utility,
)
