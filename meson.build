project(
  'oxwc',
  'c',
  version: '0.1.0',
  license: 'GPL-3.0-only',
  meson_version: '>= 1.1.0',
  default_options: [
    'c_std=c23',
    'warning_level=2',
    'buildtype=debugoptimized',
  ],
)

cc = meson.get_compiler('c')
add_project_arguments(
  '-D_POSIX_C_SOURCE=200809L',
  '-Wno-unused-parameter',
  language: 'c',
)

wayland_scanner = find_program('wayland-scanner')

wayland_server = dependency('wayland-server')
wayland_client = dependency('wayland-client')
xkbcommon = dependency('xkbcommon')
libdrm = dependency('libdrm')
gbm = dependency('gbm')
egl = dependency('egl')
glesv2 = dependency('glesv2')
libinput = dependency('libinput')
libudev = dependency('libudev')
libseat = dependency('libseat')
xcb = dependency('xcb')
xcb_composite = dependency('xcb-composite')
xcb_render = dependency('xcb-render')
xcursor = dependency('xcursor')
cairo = dependency('cairo')
pangocairo = dependency('pangocairo')
libm = cc.find_library('m', required: false)

server_protocols = [
  'xdg-shell',
  'wlr-layer-shell-unstable-v1',
  'xdg-output-unstable-v1',
  'ext-workspace-v1',
  'xdg-decoration-unstable-v1',
  'kde-server-decoration',
  'wlr-screencopy-unstable-v1',
  'wp-primary-selection-unstable-v1',
  'ext-data-control-v1',
  'wlr-data-control-unstable-v1',
  'linux-dmabuf-unstable-v1',
  'viewporter',
  'ext-session-lock-v1',
  'ext-idle-notify-v1',
  'idle-inhibit-unstable-v1',
  'xdg-activation-v1',
  'cursor-shape-v1',
  'relative-pointer-unstable-v1',
  'pointer-constraints-unstable-v1',
  'fractional-scale-v1',
  'wlr-foreign-toplevel-management-unstable-v1',
]

client_protocols = [
  'viewporter',
  'fractional-scale-v1',
  'wlr-layer-shell-unstable-v1',
  'ext-workspace-v1',
  'wlr-foreign-toplevel-management-unstable-v1',
  'xdg-shell',
]

server_proto_src = []
foreach p : server_protocols
  xml = files('lib/owl/protocols' / p + '.xml')
  server_proto_src += custom_target(
    p + '-server-header',
    input: xml,
    output: p + '-protocol.h',
    command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
  )
  server_proto_src += custom_target(
    p + '-private-code',
    input: xml,
    output: p + '-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
  )
endforeach

client_proto_src = []
foreach p : client_protocols
  xml = files('lib/owl/protocols' / p + '.xml')
  client_proto_src += custom_target(
    p + '-client-header',
    input: xml,
    output: p + '-client-protocol.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
  )
  client_proto_src += custom_target(
    p + '-client-code',
    input: xml,
    output: p + '-client-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
  )
endforeach

lua_inc = include_directories('lib/lua')
lua = static_library(
  'lua',
  files(
    'lib/lua/lapi.c',
    'lib/lua/lauxlib.c',
    'lib/lua/lbaselib.c',
    'lib/lua/lcode.c',
    'lib/lua/lcorolib.c',
    'lib/lua/lctype.c',
    'lib/lua/ldblib.c',
    'lib/lua/ldebug.c',
    'lib/lua/ldo.c',
    'lib/lua/ldump.c',
    'lib/lua/lfunc.c',
    'lib/lua/lgc.c',
    'lib/lua/linit.c',
    'lib/lua/liolib.c',
    'lib/lua/llex.c',
    'lib/lua/lmathlib.c',
    'lib/lua/lmem.c',
    'lib/lua/loadlib.c',
    'lib/lua/lobject.c',
    'lib/lua/lopcodes.c',
    'lib/lua/loslib.c',
    'lib/lua/lparser.c',
    'lib/lua/lstate.c',
    'lib/lua/lstring.c',
    'lib/lua/lstrlib.c',
    'lib/lua/ltable.c',
    'lib/lua/ltablib.c',
    'lib/lua/ltm.c',
    'lib/lua/lundump.c',
    'lib/lua/lutf8lib.c',
    'lib/lua/lvm.c',
    'lib/lua/lzio.c',
  ),
  c_args: ['-DLUA_USE_POSIX'],
  override_options: ['warning_level=0', 'c_std=gnu99'],
  dependencies: [libm],
)
lua_dep = declare_dependency(link_with: lua, include_directories: lua_inc)

owl_inc = include_directories('lib/owl/include', 'lib/owl/src')
owl = static_library(
  'owl',
  files(
    'lib/owl/src/owl.c',
    'lib/owl/src/render.c',
    'lib/owl/src/input.c',
    'lib/owl/src/session.c',
    'lib/owl/src/idle.c',
    'lib/owl/src/activation.c',
    'lib/owl/src/data_control.c',
    'lib/owl/src/foreign_toplevel.c',
    'lib/owl/src/cursor_shape.c',
    'lib/owl/src/pointer_constraints.c',
    'lib/owl/src/scale.c',
    'lib/owl/src/xwayland.c',
  ),
  server_proto_src,
  include_directories: owl_inc,
  dependencies: [
    wayland_server, xkbcommon, libdrm, gbm, egl, glesv2,
    libinput, libudev, libseat, xcb, xcb_composite, xcb_render, xcursor, libm,
  ],
)
owl_dep = declare_dependency(link_with: owl, include_directories: owl_inc)

executable(
  'oxwc',
  files(
    'src/main.c',
    'src/server.c',
    'src/config.c',
    'src/ipc.c',
  ),
  include_directories: include_directories('include'),
  dependencies: [owl_dep, lua_dep, wayland_server, xkbcommon, libm],
  install: true,
)

executable(
  'oxwc-bar',
  files(
    'bar/bar.c',
    'bar/hotkeys.c',
    'bar/config.c',
    'bar/blocks.c',
  ),
  client_proto_src,
  dependencies: [wayland_client, cairo, pangocairo, xkbcommon, libm],
  install: true,
)

executable(
  'oxwc-msg',
  files('src/msg.c'),
  install: true,
)
