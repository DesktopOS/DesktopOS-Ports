# What QEMU uses of DesktopOS, behind a C interface: memory that a guest can map, and on x86_64 the kernel's virtual
# machines, for its accelerator (../patches).
project('desktop-guest', 'c', 'cpp', default_options: ['cpp_std=c++23', 'warning_level=2'])

sources = ['memory.cpp']
dependencies = []
if host_machine.cpu_family() == 'x86_64'
  sources += 'guest.cpp'
  dependencies += dependency('capnp-vms')
endif

library = static_library('desktop-guest', sources, dependencies: dependencies, install: true)
install_headers('desktop_guest.h')
import('pkgconfig').generate(library, name: 'desktop-guest', description: 'DesktopOS virtual machines for QEMU')
