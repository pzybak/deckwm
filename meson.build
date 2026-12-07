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
xcb_icccm = dependency('xcb-icccm')

# Code without X calls. Linked into the unit tests as well as deckwm.
core_inc = include_directories('src')
core_deps = []
core_src = files(
  'src/log.c',
  'src/loop.c',
)

wm_src = files(
  'src/atoms.c',
  'src/main.c',
  'src/wm.c',
)

deckwm = executable('deckwm',
  core_src + wm_src,
  include_directories : core_inc,
  dependencies : core_deps + [xcb, xcb_icccm],
  install : true)

subdir('tests')
