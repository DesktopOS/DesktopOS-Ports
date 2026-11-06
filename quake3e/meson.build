# Quake3e: upstream's engine, its Vulkan renderer and its Unix system layer, with the window, input,
# Vulkan surface and sound in src/. Upstream's CMake and Makefile choose only SDL, X11 or Win32 for
# that layer, so this builds it instead. ports.py passes the patched copy of upstream as `upstream`.
project(
  'quake3e',
  'c',
  'cpp',
  default_options: ['buildtype=plain', 'warning_level=1'],
)

fs = import('fs')
code = get_option('upstream') / 'code'
if not fs.is_file(code / 'qcommon' / 'q_shared.c')
  error('upstream must be a patched copy of Quake3e; build through ports.py')
endif
# The bytecode compiler for the processor, as upstream's CMakeLists.txt chooses it.
compilers = {'x86_64': 'vm_x86.c', 'aarch64': 'vm_aarch64.c'}
cpu = host_machine.cpu_family()
if cpu not in compilers
  error('Quake3e is built only for x86_64 and aarch64')
endif

# Every C file of a directory, as upstream's CMakeLists.txt takes them with AUX_SOURCE_DIRECTORY.
python = find_program('python3')
list_sources = '''
import pathlib, sys
for directory in sys.argv[1:]:
    for path in sorted(pathlib.Path(directory).glob("*.c")):
        print(path)
'''

# qcommon less the bytecode compilers for other processors, and the server less its unused
# rankings, as upstream's CMakeLists.txt has them.
qcommon_sources = []
foreach path : run_command(python, '-c', list_sources, code / 'qcommon', code / 'server', check: true).stdout().strip().split('\n')
  name = fs.name(path)
  if not (name.startswith('vm_') and name not in ['vm.c', 'vm_interpreted.c', compilers[cpu]]) and name != 'sv_rankings.c'
    qcommon_sources += path
  endif
endforeach
botlib_sources = run_command(python, '-c', list_sources, code / 'botlib', check: true).stdout().strip().split('\n')
client_sources = run_command(python, '-c', list_sources, code / 'client', check: true).stdout().strip().split('\n')
renderer_sources = run_command(python, '-c', list_sources, code / 'renderercommon', code / 'renderervk', check: true).stdout().strip().split('\n')

# Downloads through libcurl and Ogg Vorbis music are not built. JPEG decoding is the SDK's
# libjpeg-turbo rather than upstream's copy.
engine_args = [
  '-DDESKTOPOS',
  '-DNDEBUG',
  '-DUSE_VULKAN_API',
  '-DUSE_SYSTEM_JPEG',
]
client_sources += [
  code / 'unix' / 'unix_main.c',
  code / 'unix' / 'unix_shared.c',
]
# On x86_64 the mixer's last step is an SSE loop, preprocessed assembly named .s, which Meson would
# assemble without the preprocessor; a copy named .S has it. Elsewhere it is upstream's C.
if cpu == 'x86_64'
  client_sources += fs.copyfile(code / 'asm' / 'snd_mix_x86_64.s', 'snd_mix_x86_64.S')
endif

jpeg = dependency('libjpeg')

# Upstream's code, built as upstream writes it and without its warnings.
engine = static_library(
  'engine',
  qcommon_sources,
  client_sources,
  renderer_sources,
  c_args: engine_args + ['-w', '-DELF'],
  dependencies: jpeg,
  override_options: ['warning_level=0'],
)
botlib = static_library(
  'botlib',
  botlib_sources,
  c_args: engine_args + ['-w', '-DBOTLIB'],
  override_options: ['warning_level=0'],
)

# The platform layer: the engine's hooks in C, and the window and sound stream in C++.
executable(
  'Quake3',
  'src/platform.c',
  'src/window.cpp',
  'src/sound.cpp',
  'src/playback.cpp',
  c_args: engine_args,
  cpp_args: engine_args,
  include_directories: include_directories(code),
  # The engine runs on the first thread, whose stack is 1 MiB unless the program asks for more.
  # Some of its frames are hundreds of KiB, as R_SubdividePatchToGrid's 717 KiB for a map's curves
  # (-fstack-usage); upstream has 8 MiB on Linux and reserves 4 MiB on Windows.
  link_args: ['-Wl,-z,stack-size=8388608'],
  link_with: [engine, botlib],
  dependencies: [
    jpeg,
    dependency('window'),
    dependency('capnp-keyboard'),
    dependency('capnp-pointer'),
    dependency('capnp-playback'),
    dependency('capnp-service_registry'),
  ],
  override_options: ['werror=true'],
)
