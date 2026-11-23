# The FFmpeg media extension: the program in src/, over FFmpeg's shared libraries, which ports.py
# builds with upstream's configure and passes here as `ffmpeg_build`, beside the patched copy of
# upstream as `ffmpeg_source`.
project(
  'ffmpeg-media',
  'cpp',
  default_options: ['buildtype=plain', 'warning_level=2', 'cpp_std=c++23'],
)

fs = import('fs')
source = get_option('ffmpeg_source')
build = get_option('ffmpeg_build')
if not fs.is_file(source / 'libavcodec' / 'avcodec.h') or not fs.is_file(build / 'libavutil' / 'avconfig.h')
  error('ffmpeg_source and ffmpeg_build must be FFmpeg and its build; build through ports.py')
endif

compiler = meson.get_compiler('cpp')
ffmpeg = []
foreach name : ['avformat', 'avcodec', 'swscale', 'swresample', 'avutil']
  ffmpeg += compiler.find_library(name, dirs: [build / 'lib' + name])
endforeach

executable(
  'FFmpegMedia',
  'src/main.cpp',
  'src/codecs.cpp',
  'src/reader.cpp',
  'src/decoders.cpp',
  # avconfig.h and ffversion.h are generated into the build.
  include_directories: include_directories(source, build, is_system: true),
  cpp_args: ['-D__STDC_CONSTANT_MACROS'],
  dependencies: ffmpeg + [dependency('mediaextension')],
  override_options: ['werror=true'],
)
