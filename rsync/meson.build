# rsync: openrsync, built for DesktopOS. Upstream's Makefile needs BSD make, which macOS does not
# have, so this builds it instead, with upstream's own configure and object list. ports.py passes
# the patched copy of upstream as `upstream`.
project('rsync', 'c', default_options: ['buildtype=plain', 'warning_level=0'])

fs = import('fs')
upstream = get_option('upstream')
if not fs.is_file(upstream / 'configure') or not fs.is_file(upstream / 'Makefile')
  error('upstream must be a patched copy of openrsync; build through ports.py')
endif

# Upstream's configure (oconfigure) compiles and links a test program for each feature, which
# works with the cross compiler, but reads tests.c from its working directory and writes config.h
# there. It runs in a directory of the build instead of the copy of upstream, which ports.py keeps
# identical to the patched source; the program finds config.h there through c_args below. Reading
# the two files makes a change to either configure the build again, and a new SDK starts it over.
cc = meson.get_compiler('c')
configured = meson.current_build_dir() / 'configure'
fs.read(upstream / 'configure')
fs.read(upstream / 'tests.c')
run_command(
  'sh',
  '-c',
  'rm -rf "$1" && mkdir "$1" && cp "$2/configure" "$2/tests.c" "$1" && cd "$1" && sh ./configure CC="$3"',
  'sh',
  configured,
  upstream,
  ' '.join(cc.cmd_array()),
  check: true,
)

# The program's objects are upstream's OBJS, then main.o.
makefile = fs.read(upstream / 'Makefile')
objects = makefile.split('\nOBJS')[1].split('\nALLOBJS')[0].replace('\\', ' ').replace('\t', ' ')
sources = [upstream / 'main.c']
foreach word : objects.replace('\n', ' ').split(' ')
  if word.endswith('.o')
    sources += upstream / word.replace('.o', '.c')
  endif
endforeach
if sources.length() < 10
  error('openrsync\'s Makefile has no OBJS list')
endif

# config.h asks for these on Linux, whose headers the C library's resemble: mlibc declares
# hcreate(), renameat() and program_invocation_short_name only with one or the other.
executable(
  'rsync',
  sources,
  c_args: ['-I' + configured, '-D_GNU_SOURCE', '-D_DEFAULT_SOURCE'],
  include_directories: include_directories(upstream),
  dependencies: [dependency('zlib'), cc.find_library('m')],
)
