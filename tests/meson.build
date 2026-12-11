unit_tests = {
  'sanity' : files('unit/test_sanity.c'),
  'json' : files('unit/test_json.c'),
  'ipc_proto' : files('unit/test_ipc_proto.c'),
  'words' : files('unit/test_words.c'),
  'config' : files('unit/test_config.c'),
  'tree' : files('unit/test_tree.c'),
  'grid' : files('unit/test_grid.c'),
  'text' : files('unit/test_text.c'),
  'procstat' : files('unit/test_procstat.c'),
  'theme' : files('unit/test_theme.c'),
  'status' : files('unit/test_status.c'),
  'bar' : files('unit/test_bar.c'),
  'fx' : files('unit/test_fx.c'),
  'console' : files('unit/test_console.c'),
  'desktop' : files('unit/test_desktop.c'),
  'map' : files('unit/test_map.c'),
  'osd' : files('unit/test_osd.c'),
  'notify' : files('unit/test_notify.c'),
  'lockui' : files('unit/test_lockui.c'),
  'profile' : files('unit/test_profile.c'),
  'bootui' : files('unit/test_bootui.c'),
  'setup' : files('unit/test_setup.c'),
  'damage' : files('unit/test_damage.c'),
}

lsan_env = 'LSAN_OPTIONS=suppressions=' + meson.current_source_dir() / 'lsan.supp'

foreach name, src : unit_tests
  exe = executable('test_' + name, src,
    include_directories : include_directories('unit'),
    dependencies : core)
  test(name, exe, suite : 'unit',
    env : [lsan_env, 'DECKWM_FONT_DIR=' + meson.project_source_root() / 'data/fonts',
           'DECKWM_SOURCE_THEMES=' + meson.project_source_root() / 'data/themes'])
endforeach

# pulseloop.c is libpulse's main loop interface without calls into
# libpulse, so it is tested on its own with only libpulse's headers.
test('pulseloop', executable('test_pulseloop',
    files('unit/test_pulseloop.c', '../src/pulseloop.c'),
    include_directories : include_directories('unit'),
    dependencies : [core, libpulse.partial_dependency(compile_args : true, includes : true)]),
  suite : 'unit', env : [lsan_env])

testclient = executable('deckwm-testclient',
  meson.project_source_root() / 'tools/testclient.c',
  dependencies : [xcb, xcb_icccm, xcb_randr])

notify_test = executable('deckwm-notify-test',
  meson.project_source_root() / 'tools/notify-test.c',
  dependencies : [libsystemd])
fake_logind = executable('fake-logind',
  meson.project_source_root() / 'tools/fake-logind.c',
  dependencies : [libsystemd])
pulse_test = executable('deckwm-pulse-test',
  meson.project_source_root() / 'tools/pulse-test.c',
  dependencies : [dependency('libpulse')])

xvfb = find_program('Xvfb', required : false)
# Keys and clicks are sent with xdotool; without it most tests would fail
# for that reason alone.
xdotool = find_program('xdotool', required : false)
if get_option('integration_tests') and not (xvfb.found() and xdotool.found())
  warning('integration tests skipped: they need Xvfb and xdotool')
endif
if get_option('integration_tests') and xvfb.found() and xdotool.found()
  integ_runner = find_program('integ/run.sh')
  integ_env = [
    'DECKWM_TESTCLIENT=' + testclient.full_path(),
    'DECKWM_MSG=' + deckwm_msg.full_path(),
    'DECKWM_NOTIFY=' + notify_test.full_path(),
    'DECKWM_FAKE_LOGIND=' + fake_logind.full_path(),
    'DECKWM_PULSE_TEST=' + pulse_test.full_path(),
    lsan_env,
  ]
  # Screen sizes for tests that need something other than 1920x1080.
  integ_sizes = { 'outputs' : '2880x1080', 'pointer_output' : '2880x1080', 'bar' : '2880x1080' }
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
    'outputs',
    'pointer_output',
    'compositor',
    'egl_platform',
    'status',
    'bar',
    'effects',
    'console',
    'map',
    'laptop',
    'notify',
    'lock',
    'startup',
    'setup',
    't490_check',
  ]
  foreach name : integ_tests
    test('integ_' + name, integ_runner,
      args : [deckwm.full_path(), meson.current_source_dir() / 'integ' / (name + '.sh')],
      depends : [deckwm, deckwm_msg, testclient, notify_test, fake_logind, pulse_test,
                 auth_deckwm, saver_deckwm, deckwm_setup],
      env : integ_env + ['DECKWM_TEST_SIZE=' + integ_sizes.get(name, '1920x1080')],
      suite : 'integ',
      is_parallel : false,
      timeout : 60)
  endforeach
endif
