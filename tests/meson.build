unit_tests = {
  'sanity' : files('unit/test_sanity.c'),
  'json' : files('unit/test_json.c'),
  'ipc_proto' : files('unit/test_ipc_proto.c'),
  'words' : files('unit/test_words.c'),
  'config' : files('unit/test_config.c'),
  'tree' : files('unit/test_tree.c'),
  'grid' : files('unit/test_grid.c'),
}

foreach name, src : unit_tests
  exe = executable('test_' + name, src,
    include_directories : include_directories('unit'),
    dependencies : core)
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
  integ_env.set('DECKWM_MSG', deckwm_msg.full_path())
  integ_tests = [
    'start_stop',
    'another_wm',
    'manage',
    'ipc',
    'keys',
    'default_config',
    'tiling',
    'compat',
    'grid',
    'floating',
    'restart',
  ]
  foreach name : integ_tests
    test('integ_' + name, integ_runner,
      args : [deckwm.full_path(), meson.current_source_dir() / 'integ' / (name + '.sh')],
      depends : [deckwm, deckwm_msg, testclient],
      env : integ_env,
      suite : 'integ',
      is_parallel : false,
      timeout : 60)
  endforeach
endif
