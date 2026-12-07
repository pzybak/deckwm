unit_tests = {
  'sanity' : files('unit/test_sanity.c'),
}

foreach name, src : unit_tests
  exe = executable('test_' + name, src + core_src,
    include_directories : [core_inc, include_directories('unit')],
    dependencies : core_deps)
  test(name, exe, suite : 'unit')
endforeach

testclient = executable('deckwm-testclient',
  meson.project_source_root() / 'tools/testclient.c',
  dependencies : [xcb, xcb_icccm])

xvfb = find_program('Xvfb', required : false)
if get_option('integration_tests') and xvfb.found()
  integ_runner = find_program('integ/run.sh')
  integ_env = environment()
  integ_env.set('DECKWM_TESTCLIENT', testclient.full_path())
  integ_tests = [
    'start_stop',
    'another_wm',
    'manage',
  ]
  foreach name : integ_tests
    test('integ_' + name, integ_runner,
      args : [deckwm.full_path(), meson.current_source_dir() / 'integ' / (name + '.sh')],
      depends : [deckwm, testclient],
      env : integ_env,
      suite : 'integ',
      is_parallel : false,
      timeout : 60)
  endforeach
endif
