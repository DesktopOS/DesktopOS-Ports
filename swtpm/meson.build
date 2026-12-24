# swtpm, built from the list of sources in upstream's Makefile.am. Upstream's own build is autotools, whose configure
# script is made by tools the build machines need for nothing else. ports.py passes the patched copy of upstream as
# `upstream`.
project(
  'swtpm',
  'c',
  'cpp',
  default_options: ['buildtype=release', 'cpp_std=c++23', 'warning_level=2'],
)

fs = import('fs')
upstream = get_option('upstream')
if not fs.is_file(upstream / 'configure.ac')
  error('upstream must be a patched copy of swtpm; build through ports.py')
endif

glib = dependency('glib-2.0')
crypto = dependency('libcrypto')

# The program: `swtpm socket`, a TPM behind a socket, as QEMU's `-tpmdev emulator` uses one. The FUSE device and what
# makes and signs the certificates a manufacturer would are left out.
sources = []
foreach line : fs.read(upstream / 'src' / 'swtpm' / 'Makefile.am').split('\n')
  name = line.replace('\\', '').strip()
  if name.endswith('.c') and name.split(' ').length() == 1 and name not in ['cuse_tpm.c', 'threadpool.c']
    sources += upstream / 'src' / 'swtpm' / name
  endif
endforeach

# The version, as major, minor and micro, is the second argument of configure.ac's AC_INIT.
foreach line : fs.read(upstream / 'configure.ac').split('\n')
  if line.startswith('AC_INIT(')
    version = line.split('[')[2].split(']')[0]
  endif
endforeach
configuration = configuration_data()
configuration.set_quoted('PACKAGE', 'swtpm')
configuration.set_quoted('VERSION', version)
configure_file(output: 'config.h', configuration: configuration)
configuration = configuration_data()
foreach part, value : {'MAJOR': 0, 'MINOR': 1, 'MICRO': 2}
  configuration.set('SWTPM_VER_' + part, version.split('.')[value])
endforeach
configure_file(input: upstream / 'include' / 'swtpm.h.in', output: 'swtpm.h', configuration: configuration)

json = static_library('json', 'src/json.cpp', dependencies: [glib, dependency('settings')])

executable(
  'swtpm',
  sources,
  upstream / 'src' / 'utils' / 'swtpm_utils.c',
  dependencies: [glib, crypto, dependency('libtpms')],
  link_with: json,
  include_directories: include_directories(
    'src',
    upstream / 'include',
    upstream / 'include' / 'swtpm',
    upstream / 'src' / 'swtpm',
    upstream / 'src' / 'utils',
  ),
  c_args: ['-w', '-DOPENSSL_SUPPRESS_DEPRECATED'],
  override_options: ['warning_level=0'],
)
