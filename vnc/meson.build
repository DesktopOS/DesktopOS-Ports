# VNC: the client in src/ over libvncclient, which ports.py builds with upstream's CMake and passes
# here as `libvncserver_build`, beside the patched copy of upstream as `upstream`.
project(
  'vnc',
  'cpp',
  default_options: ['buildtype=plain', 'warning_level=1', 'cpp_std=c++23'],
)

fs = import('fs')
library = get_option('libvncserver_build') / 'libvncclient.a'
if not fs.is_file(library) or not fs.is_file(get_option('upstream') / 'include' / 'rfb' / 'rfbclient.h')
  error('upstream and libvncserver_build must be LibVNCServer and its build; build through ports.py')
endif

executable(
  'VNC',
  'src/main.cpp',
  'src/connection.cpp',
  'src/viewer.cpp',
  'src/keys.cpp',
  # For getpass.
  cpp_args: ['-D_DEFAULT_SOURCE=1'],
  # rfbconfig.h is generated into the build's include directory.
  include_directories: include_directories(
    get_option('upstream') / 'include',
    get_option('libvncserver_build') / 'include',
  ),
  link_args: [library],
  link_depends: [library],
  dependencies: [
    dependency('zlib'),
    dependency('libjpeg'),
    dependency('openssl'),
    dependency('window'),
    dependency('drawing'),
    dependency('skia'),
    dependency('capnp-keyboard'),
    dependency('capnp-pointer'),
  ],
  override_options: ['werror=true'],
)
