# libtpms, built from the list of sources in upstream's Makefile.am. Upstream's own build is autotools, whose configure
# script is made by tools the build machines need for nothing else. ports.py passes the patched copy of upstream as
# `upstream`.
project('libtpms', 'c', default_options: ['warning_level=0'])

fs = import('fs')
upstream = get_option('upstream')
if not fs.is_file(upstream / 'configure.ac')
  error('upstream must be a patched copy of libtpms; build through ports.py')
endif

crypto = dependency('libcrypto')

sources = []
foreach line : fs.read(upstream / 'src' / 'Makefile.am').split('\n')
  name = line.replace('\\', '').strip()
  if name.endswith('.c') and name.split(' ').length() == 1 and not name.contains('tpm12')
    source = upstream / 'src' / name
    if source not in sources
      sources += source
    endif
  endif
endforeach

# The version is the second argument of configure.ac's AC_INIT.
foreach line : fs.read(upstream / 'configure.ac').split('\n')
  if line.startswith('AC_INIT(')
    version = line.split('[')[2].split(']')[0]
  endif
endforeach

# TPM 2.0 alone, with OpenSSL's cryptography.
configuration = configuration_data()
configuration.set('WITH_TPM2', 1)
configuration.set('USE_OPENSSL_CRYPTO_LIBRARY', 1)
configure_file(output: 'config.h', configuration: configuration)

library = static_library(
  'tpms',
  sources,
  dependencies: crypto,
  include_directories: include_directories(
    '.',
    upstream / 'include',
    upstream / 'include' / 'libtpms',
    upstream / 'src',
    upstream / 'src' / 'tpm2',
    upstream / 'src' / 'tpm2' / 'crypto',
    upstream / 'src' / 'tpm2' / 'crypto' / 'openssl',
  ),
  c_args: [
    '-w',
    '-include',
    'tpm_library_conf.h',
    '-DTPM_LIBTPMS_CALLBACKS',
    '-DTPM_NV_DISK',
    '-D_POSIX_',
    '-DTPM_POSIX',
    '-DOPENSSL_SUPPRESS_DEPRECATED',
    '-DUSE_OPENSSL_FUNCTIONS_SYMMETRIC=1',
    '-DUSE_OPENSSL_FUNCTIONS_EC=1',
    '-DUSE_OPENSSL_FUNCTIONS_ECDSA=1',
    '-DUSE_OPENSSL_FUNCTIONS_RSA=1',
    '-DUSE_OPENSSL_FUNCTIONS_SSKDF=1',
    '-DUSE_EC_POINT_GET_AFFINE_COORDINATES_API=1',
  ],
  install: true,
)

headers = []
foreach name : ['error', 'library', 'memory', 'nvfilename', 'tis', 'types']
  headers += upstream / 'include' / 'libtpms' / f'tpm_@name@.h'
endforeach
install_headers(headers, subdir: 'libtpms')
import('pkgconfig').generate(library, name: 'libtpms', description: 'Software TPM library', version: version)
