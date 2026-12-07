project('deckwm', 'c',
  version : '0.1.0',
  license : 'MIT',
  meson_version : '>= 0.60.0',
  default_options : [
    'c_std=c11',
    'warning_level=3',
    'werror=true',
    'buildtype=debugoptimized',
  ])

cc = meson.get_compiler('c')
add_project_arguments(
  '-D_GNU_SOURCE',
  '-DDECKWM_VERSION="@0@"'.format(meson.project_version()),
  cc.get_supported_arguments([
    '-Wshadow',
    '-Wstrict-prototypes',
    '-Wmissing-prototypes',
    '-Wno-unused-parameter',
  ]),
  language : 'c')

xcb = dependency('xcb')

# Pure model code: no X calls, unit tested without a server.
core_inc = include_directories('src')
core_src = files()

deckwm = executable('deckwm',
  core_src + files('src/main.c', 'src/log.c'),
  include_directories : core_inc,
  dependencies : [xcb],
  install : true)

subdir('tests')
