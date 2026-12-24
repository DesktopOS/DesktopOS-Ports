# QEMU

This port builds the [QEMU](https://www.qemu.org) 11.2 machine emulator as the `qemu` bundle for
x86_64 and aarch64. It emulates a PC and an aarch64 machine by translating their code, and on an
x86_64 computer it runs a PC's processors on the kernel's own
[virtual machines](https://github.com/desktopos/DesktopOS/blob/master/kernel/guests.md).

The bundle holds:

| Program | What it does |
|---|---|
| `qemu` | Emulates the computer's own kind of machine. `qemu-system-x86_64`, or `qemu-system-aarch64` on an aarch64 computer, is a link to it |
| `qemu-system-aarch64`, or `qemu-system-x86_64` on an aarch64 computer | Emulates the other |
| `qemu-img` | Makes, converts and describes disk images |
| `share/qemu` | The firmware the machines start with: SeaBIOS, UEFI, and what the emulated cards hold |

## Building and installing

```sh
./ports.py build qemu --arch all
./ports.py install qemu
```

It needs what QEMU's own build does on the build machine: Python, Ninja, `bzip2` and a C compiler.

## Running

From Terminal the programs are on the path, as those of
[every installed bundle](../README.md#installing) are. `-accel desktop` uses the kernel's virtual
machines; without it QEMU translates, which is much slower. To start a PC from an installer's
image with a new disk of 40 GB:

```sh
qemu-img create -f qcow2 disk.qcow2 40G
qemu -accel desktop -cpu host -smp 4 -m 4G -M q35 \
    -drive file=disk.qcow2,if=virtio -cdrom installer.iso \
    -nic user,model=virtio-net-pci -usb -device usb-tablet
```

The machine's screen is on a VNC server at `127.0.0.1:5900`, or the next port that is free, which
only this computer reaches. [VNC](../vnc/README.md) shows it: `VNC 127.0.0.1`. `usb-tablet` keeps
the pointer where the viewer's is. `-display none` or `-vnc none` leaves the screen out, and
`-nographic` puts the machine's serial port in the Terminal.

For UEFI rather than a BIOS, give the machine the firmware and a copy of its empty variables, which
it writes to:

```sh
cp /User/Apps/qemu/share/qemu/edk2-i386-vars.fd vars.fd
qemu -accel desktop -M q35 \
    -drive if=pflash,format=raw,readonly=on,file=/User/Apps/qemu/share/qemu/edk2-x86_64-code.fd \
    -drive if=pflash,format=raw,file=vars.fd ...
```

An aarch64 machine starts with UEFI from `edk2-aarch64-code.fd` and `edk2-aarch64-vars.fd` in the
same way, with `-M virt -cpu max`.

The bundle declares [`vms.guests`](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#other-monitors),
to create virtual machines, `network:internet` and `network:local`, for the machine's network and
the VNC server, and `jit`, for its translator.

### Windows

Windows 11 needs UEFI and a TPM, which [swtpm](../swtpm/README.md) gives it, and has drivers for an
NVMe disk and an e1000e network card. With an installer's image from Microsoft, and `vars.fd` made as
above:

```sh
qemu-img create -f qcow2 windows.qcow2 80G
mkdir -p tpm
swtpm socket --tpm2 --tpmstate dir=tpm --ctrl type=unixio,path=/tmp/tpm.sock &
qemu -accel desktop -M q35,hpet=off -smp 4 -m 6G \
    -cpu host,hv-relaxed,hv-vapic,hv-time,hv-vpindex,hv-frequencies \
    -drive if=pflash,format=raw,readonly=on,file=/User/Apps/qemu/share/qemu/edk2-x86_64-code.fd \
    -drive if=pflash,format=raw,file=vars.fd \
    -chardev socket,id=tpm,path=/tmp/tpm.sock -tpmdev emulator,id=tpm0,chardev=tpm \
    -device tpm-crb,tpmdev=tpm0 \
    -drive file=windows.qcow2,if=none,id=disk -device nvme,drive=disk,serial=windows \
    -cdrom windows11.iso -nic user,model=e1000e -device qemu-xhci -device usb-tablet
```

With the `hv-` options Windows reads the time without returning to QEMU, and it is much slower without
them. It also starts programs faster with `hpet=off`. Press a key in the viewer as the machine starts,
and it starts the installer.

The firmware has no Secure Boot, which the installer checks for. To have it go on without, press
Shift+F10 at its first page and enter:

```bat
reg add HKLM\SYSTEM\Setup\LabConfig /v BypassSecureBootCheck /t REG_DWORD /d 1
```

## How it is ported

[port.py](port.py) builds QEMU's release archive with its own configure script, with every optional
feature off that it does not name. It links [GLib](../glib/README.md), and pixman, libfdt and
[libslirp](../external/libslirp), QEMU's user-mode network, built statically; libpng, libjpeg-turbo,
zlib and zstd are the SDK's. QEMU's release has no template for the variables of an x86 machine's
UEFI firmware, so the recipe makes the empty one edk2's source describes.

[src](src) is what QEMU uses of DesktopOS, a C++ library with a C interface
([desktop_guest.h](src/desktop_guest.h)): the machine's memory, and on x86_64 the calls that make
and run a virtual machine.

The [patches](patches) add to QEMU:

- **DesktopOS as a host**, in its build.
- **The machine's memory in pagesets**, which the kernel can map into a virtual machine and QEMU
  both.
- **Coroutines** that switch stacks themselves, since the C library has no `makecontext`.
- **The `desktop` accelerator** (`target/i386/desktop`).

### The accelerator

The kernel runs the guest's instructions and returns to QEMU for the rest, and QEMU keeps the
interrupt controllers and timers, as it does with NVMM on NetBSD. Each virtual processor is a thread
in [`desktop-all.c`](patches)'s loop, which answers what the guest did: memory with nothing mapped,
whose instruction QEMU's shared x86 emulator carries out, ports, CPUID, model-specific registers and
halts.

- **Memory.** QEMU's memory is mapped into the guest as it changes (`desktop-memory.c`). While the
  display follows what a guest draws, the memory it draws in cannot be written: the first write to
  each 64 KB returns to QEMU, which notes it and lets the rest through until the display has looked.
- **The processor.** `-cpu host` is the computer's processor with what the kernel keeps for a guest
  (`desktop-cpu.c`). It leaves out AVX-512, performance counters, `monitor` and `mwait`,
  protection keys and virtualization itself.
- **Time.** The guest is told it runs on KVM, whose clock QEMU gives it: Linux and FreeBSD read the
  time from the time stamp counter, without returning to QEMU.
- **Windows.** QEMU's `hv-relaxed`, `hv-vapic`, `hv-time`, `hv-vpindex` and `hv-frequencies` give the
  guest those parts of Hyper-V's interface, and its other `hv-` options are refused
  (`desktop-hyperv.c`). KVM's follows it, and Linux uses that.

## What does not work

Under `-accel desktop`:

- Saving, snapshots of a running machine and migration. A disk image's own snapshots work with
  `qemu-img`.
- Breakpoints and single steps through `-gdb`.
- System management mode, so UEFI firmware with Secure Boot (`edk2-x86_64-secure-code.fd`) does not
  start.
- QEMU's `mce` command: the guest is not told of the machine check.
- Virtual machines inside the guest.

With either accelerator:

- Sound is silent or a file: there is no audio driver for the system's sound.
- USB devices and disks of the computer's own cannot be given to a machine.
- `-daemonize`, since there is no `fork`. A shell's `&` keeps it in the background.
- `ping` from a guest to beyond the user-mode network.
