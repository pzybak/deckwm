project('deckwm', 'c',
  version : '1.1.0',
  license : 'MIT',
  meson_version : '>= 0.60.0',
  default_options : [
    'c_std=c11',
    'warning_level=3',
    # Off so a new compiler warning can't break packagers' builds;
    # tools/check.sh and development builds pass -Dwerror=true.
    'werror=false',
    'buildtype=debugoptimized',
  ])

cc = meson.get_compiler('c')
add_project_arguments(
  '-D_GNU_SOURCE',
  '-DDECKWM_VERSION="@0@"'.format(meson.project_version()),
  '-DDECKWM_FONT_DIR="@0@"'.format(get_option('prefix') / get_option('datadir') / 'deckwm/fonts'),
  '-DDECKWM_SOURCE_FONT_DIR="@0@"'.format(meson.project_source_root() / 'data/fonts'),
  '-DDECKWM_SOURCE_DATA_DIR="@0@"'.format(meson.project_source_root() / 'data'),
  '-DDECKWM_THEME_DIR="@0@"'.format(get_option('prefix') / get_option('datadir') / 'deckwm/themes'),
  '-DDECKWM_SOURCE_THEME_DIR="@0@"'.format(meson.project_source_root() / 'data/themes'),
  '-DDECKWM_LIBEXEC_DIR="@0@"'.format(get_option('prefix') / get_option('libexecdir') / 'deckwm'),
  cc.get_supported_arguments([
    '-Wshadow',
    '-Wstrict-prototypes',
    '-Wmissing-prototypes',
    '-Wno-unused-parameter',
    # snprintf truncation is how bounded strings are built here on purpose.
    '-Wno-format-truncation',
  ]),
  language : 'c')

xcb = dependency('xcb')
xcb_icccm = dependency('xcb-icccm')
xcb_res = dependency('xcb-res')
xcb_randr = dependency('xcb-randr')
libsystemd = dependency('libsystemd')
libpulse = dependency('libpulse')
sys_deps = [libpulse, libsystemd]
gfx_deps = [
  dependency('egl'),
  dependency('glesv2'),
  dependency('x11'),           # EGL's X11 platform; see src/xlibdpy.h
  dependency('xcb-composite'),
  dependency('xcb-damage'),
  dependency('xcb-xfixes'),
  dependency('xcb-shm'),
  dependency('xcb-shape'),
]
xcb_xkb = dependency('xcb-xkb')
# Idle time for `lock idle`. Part of libxcb on Arch; a separate -dev
# package on Debian/Ubuntu. Without it, idle locking is left out.
xcb_screensaver = dependency('xcb-screensaver', required : false)
if xcb_screensaver.found()
  add_project_arguments('-DHAVE_XCB_SCREENSAVER', language : 'c')
endif
# Whether the display is on (DPMS), to stop drawing while it is off. Part
# of libxcb on Arch; libxcb-dpms0-dev on Debian/Ubuntu. Without it only
# the lock screen pauses drawing.
xcb_dpms = dependency('xcb-dpms', required : false)
if xcb_dpms.found()
  add_project_arguments('-DHAVE_XCB_DPMS', language : 'c')
endif
xkbcommon = dependency('xkbcommon')
xkbcommon_x11 = dependency('xkbcommon-x11')

# Build helper that turns a data file into a C string.
embed = executable('embed', 'tools/embed.c', native : true)
default_config_c = custom_target('default_config',
  input : 'data/config',
  output : 'default_config.c',
  command : [embed, 'deckwm_default_config', '@INPUT@', '@OUTPUT@'])

# Code without X calls. Linked into the unit tests as well as deckwm.
core_inc = include_directories('src')
core_deps = [cc.find_library('m'), xkbcommon,
  dependency('freetype2'), dependency('harfbuzz'), dependency('fontconfig')]
core_src = files(
  'src/bar.c',
  'src/buf.c',
  'src/cfgedit.c',
  'src/config.c',
  'src/distro.c',
  'src/console.c',
  'src/damage.c',
  'src/deco.c',
  'src/desktop.c',
  'src/fx.c',
  'src/grid.c',
  'src/lockui.c',
  'src/map.c',
  'src/notify.c',
  'src/osd.c',
  'src/bootui.c',
  'src/procstat.c',
  'src/profile.c',
  'src/raster.c',
  'src/status.c',
  'src/theme.c',
  'src/ipc_proto.c',
  'src/json.c',
  'src/log.c',
  'src/loop.c',
  'src/text.c',
  'src/tree.c',
  'src/words.c',
)

wm_src = files(
  'src/atoms.c',
  'src/client.c',
  'src/commands.c',
  'src/comp.c',
  'src/xlibdpy.c',
  'src/deck.c',
  'src/floating.c',
  'src/gridmap.c',
  'src/ipc.c',
  'src/keys.c',
  'src/laptop.c',
  'src/lock.c',
  'src/notifyd.c',
  'src/main.c',
  'src/output.c',
  'src/query.c',
  'src/pulseloop.c',
  'src/restart.c',
  'src/boot.c',
  'src/startup.c',
  'src/volume.c',
  'src/wifi.c',
  'src/spawn.c',
  'src/tray.c',
  'src/wm.c',
)

core_lib = static_library('deckwm-core', core_src,
  include_directories : core_inc,
  dependencies : core_deps)
core = declare_dependency(link_with : core_lib, include_directories : core_inc,
  dependencies : core_deps)

deckwm = executable('deckwm',
  wm_src + [default_config_c],
  dependencies : [core, xcb, xcb_icccm, xcb_randr, xcb_res, xcb_xkb, xkbcommon_x11,
    xcb_screensaver, xcb_dpms] + gfx_deps + sys_deps,
  install : true)

# The lock screen's helpers, run by xsecurelock (their names must start
# with auth_ / saver_).
helper_src = files('src/lockhelper.c')
helper_deps = [core, xcb, xcb_randr, xcb_xkb]
auth_deckwm = executable('auth_deckwm', ['src/auth_deckwm.c', default_config_c] + helper_src,
  dependencies : helper_deps,
  install : true, install_dir : get_option('libexecdir') / 'deckwm')
saver_deckwm = executable('saver_deckwm', ['src/saver_deckwm.c', default_config_c] + helper_src,
  dependencies : helper_deps,
  install : true, install_dir : get_option('libexecdir') / 'deckwm')

# The config wizard (deckwm starts it at a login without a config).
deckwm_setup = executable('deckwm-setup', ['src/setup.c', default_config_c],
  dependencies : [core, dependency('ncursesw')],
  install : true)

deckwm_msg = executable('deckwm-msg',
  files('src/buf.c', 'src/ipc_proto.c', 'src/json.c', 'src/msg.c'),
  include_directories : core_inc,
  dependencies : [cc.find_library('m')],
  install : true)

install_data('data/deckwm-terminal', install_dir : get_option('bindir'),
  install_mode : 'rwxr-xr-x')
install_data('data/config', install_dir : get_option('sysconfdir') / 'xdg/deckwm')
install_data('data/fonts/VT323-Regular.ttf', 'data/fonts/ShareTechMono-Regular.ttf',
  'data/fonts/OFL-VT323.txt', 'data/fonts/OFL-ShareTechMono.txt',
  install_dir : get_option('datadir') / 'deckwm/fonts')
install_data('data/themes/phosphor-green.theme', 'data/themes/phosphor-amber.theme',
  'data/themes/sprawl-noir.theme',
  install_dir : get_option('datadir') / 'deckwm/themes')
# The login entry for display managers (lightdm, sddm, gdm).
install_data('data/deckwm.desktop', install_dir : get_option('datadir') / 'xsessions')
install_man('man/deckwm.1', 'man/deckwm.5', 'man/deckwm-msg.1', 'man/deckwm-setup.1')

subdir('tests')
