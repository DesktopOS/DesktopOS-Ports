# Doom: DoomGeneric's engine with the native adapter in src/. DoomGeneric has only a Makefile per
# platform, so this builds it instead. ports.py passes the patched copy of upstream as `upstream`.
project(
  'doom',
  'c',
  'cpp',
  default_options: ['buildtype=plain', 'warning_level=1'],
)

fs = import('fs')
upstream = get_option('upstream') / 'doomgeneric'
if not fs.is_file(upstream / 'Makefile')
  error('upstream must be a patched copy of DoomGeneric; build through ports.py')
endif

# The engine's sources are upstream's SRC_DOOM list, less the X11 frontend.
engine_sources = []
foreach line : fs.read(upstream / 'Makefile').split('\n')
  if line.startswith('SRC_DOOM')
    foreach object : line.split('=')[1].strip().split(' ')
      if object != '' and object != 'doomgeneric_xlib.o'
        engine_sources += upstream / object.replace('.o', '.c')
      endif
    endforeach
  endif
endforeach
if engine_sources.length() == 0
  error('DoomGeneric\'s Makefile has no SRC_DOOM list')
endif

doom_args = [
  '-D_DEFAULT_SOURCE=1',
  '-DFEATURE_SOUND=1',
  '-DDOOMGENERIC_RESX=320',
  '-DDOOMGENERIC_RESY=200',
]
doom_include = include_directories(upstream, 'src')

# Upstream's code, built as upstream writes it and without its warnings.
engine = static_library(
  'engine',
  engine_sources,
  c_args: doom_args + ['-w'],
  include_directories: doom_include,
  override_options: ['warning_level=0'],
)

executable(
  'Doom',
  'src/main.cpp',
  'src/audio.cpp',
  'src/playback.cpp',
  'src/music.cpp',
  'src/synth.cpp',
  'src/mixer.cpp',
  cpp_args: doom_args,
  include_directories: [doom_include, include_directories(get_option('adlmidi') / 'include')],
  link_with: engine,
  link_args: [get_option('adlmidi_library')],
  link_depends: [get_option('adlmidi_library')],
  dependencies: [
    dependency('window'),
    dependency('drawing'),
    dependency('skia'),
    dependency('capnp-keyboard'),
    dependency('capnp-playback'),
    dependency('capnp-service_registry'),
  ],
  override_options: ['werror=true'],
)

# The mixer has no platform dependencies, so it is checked on the build machine.
add_languages('cpp', native: true)
mixer_test = executable(
  'mixer-test',
  'src/mixer_test.cpp',
  'src/mixer.cpp',
  native: true,
  override_options: ['cpp_std=c++23', 'werror=true'],
)
test('PCM mixing', mixer_test)
