project(
  'dwc',
  'c',
  version: '0.0.1',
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

wayland_server = dependency('wayland-server')
libdrm = dependency('libdrm')
gbm = dependency('gbm')
egl = dependency('egl')
glesv2 = dependency('glesv2')
libseat = dependency('libseat')
libm = cc.find_library('m', required: false)

owl_inc = include_directories('lib/owl/include', 'lib/owl/src')
owl = static_library(
  'owl',
  files(
    'lib/owl/src/owl.c',
    'lib/owl/src/render.c',
    'lib/owl/src/session.c',
  ),
  include_directories: owl_inc,
  dependencies: [
    wayland_server, libdrm, gbm, egl, glesv2,
    libseat, libm,
  ],
)
owl_dep = declare_dependency(link_with: owl, include_directories: owl_inc)
