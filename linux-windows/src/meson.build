project('desktop-windows', 'c', default_options: ['c_std=gnu17', 'warning_level=2', 'werror=true'])

wlroots = dependency('wlroots-0.19', static: true)
dependencies = [
  wlroots,
  dependency('wayland-server'),
  dependency('xkbcommon'),
  dependency('pixman-1'),
  dependency('libdrm'),
  dependency('libsystemd'),
  dependency('xcb'),
  dependency('xcb-icccm'),
  dependency('xcb-ewmh'),
  meson.get_compiler('c').find_library('m'),
]

# wlroots's headers include those of the protocols it implements.
scanner = find_program('wayland-scanner', native: true)
protocols = dependency('wayland-protocols').get_variable('pkgdatadir')
headers = []
foreach protocol : [
  'stable/xdg-shell/xdg-shell.xml',
  'staging/cursor-shape/cursor-shape-v1.xml',
  'staging/fractional-scale/fractional-scale-v1.xml',
  'staging/linux-drm-syncobj/linux-drm-syncobj-v1.xml',
  'stable/linux-dmabuf/linux-dmabuf-v1.xml',
  'unstable/pointer-constraints/pointer-constraints-unstable-v1.xml',
  'unstable/text-input/text-input-unstable-v3.xml',
  'unstable/xdg-decoration/xdg-decoration-unstable-v1.xml',
  'stable/tablet/tablet-v2.xml',
]
  headers += custom_target(
    input: protocols / protocol,
    output: '@BASENAME@-protocol.h',
    command: [scanner, 'server-header', '@INPUT@', '@OUTPUT@'],
  )
endforeach

executable(
  'desktop-windows',
  [
    'bus.c',
    'host.c',
    'input.c',
    'insert.c',
    'main.c',
    'notices.c',
    'output.c',
    'portal.c',
    'program.c',
    'transfer.c',
    'tray.c',
    'window.c',
    'x11.c',
    'xdg.c',
    headers,
  ],
  c_args: ['-D_GNU_SOURCE', '-DWLR_USE_UNSTABLE', '-Wno-unused-parameter', '-Wno-missing-field-initializers', '-Wno-sign-compare'],
  dependencies: dependencies,
  include_directories: include_directories(get_option('desktop')),
  # The GPU's drivers and the session's libraries have their own of what is linked in.
  link_args: ['-Wl,--exclude-libs,ALL', '-Wl,--no-export-dynamic'],
  install: true,
)
