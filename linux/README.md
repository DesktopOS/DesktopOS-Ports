# linux

This port builds the Linux that DesktopOS runs in a virtual machine for the `linux` command
([services/vms.md](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md)):
a [Linux 7.3.11](https://kernel.org) kernel and a system image of
[Alpine Linux 3.25](https://alpinelinux.org)'s root file system with the agent and
[Docker Engine 29.10.2](https://docs.docker.com/engine/)'s static programs, as the `Linux`
bundle for x86_64 and aarch64. The image also has what programs with windows need,
which [linux-windows](../linux-windows/README.md) builds, and on x86_64 the GPU drivers for Linux's
programs, which [linux-mesa](../linux-mesa/README.md) and
[linux-media-driver](../linux-media-driver/README.md) build. It is not a program: VmManager reads its
files.

## Building and installing

```sh
./ports.py build linux --arch aarch64
```

stages `out/aarch64/Linux`:

```
Linux/Kernel                       the kernel: on x86_64 an ELF file whose entry the worker jumps
                                   to, and on aarch64 the image the arm64 boot protocol loads
Linux/System.img                   the system image, EROFS
Linux/Licenses/Linux.txt           Linux's COPYING, with GPL-2.0.txt and Linux-syscall-note.txt
Linux/Licenses/Alpine.txt          the image's Alpine packages and each one's license
Linux/Licenses/Docker.txt          Docker's programs and each one's license, with Apache-2.0.txt and
                                   MIT.txt
Linux/Licenses/wlroots.txt         the window bridge's library's, with Debian.txt, of the packages
                                   its session has files of
Linux/Licenses/Mesa.txt            on x86_64, Mesa's, with media-driver.txt and those of what is
                                   linked into the two
Linux/Licenses/Source.txt          where the source of all of it is, and the offer of a copy
```

It builds linux-windows too, and for x86_64 the ports of the GPU drivers.

Linux's source has files whose names differ only in case, so on a Mac its source, build and work
tree are on a case-sensitive disk image (`CASE_SENSITIVE` in [the recipes](../README.md#recipes)).

For a QEMU run, with the machine stopped, `./ports.py install linux --mode test --arch aarch64`
puts it in the test media's data volume as `/User/Apps/Linux`, which the suite's `linux` test
needs, and without `--mode` in the production build's.

## Source

The kernel, BusyBox, apk-tools and some of the Debian packages are under the GPL, and others under the
LGPL, as are glibc and libseccomp, which some of Docker's programs have built in. So whoever is given
the bundle has a right to their source. `Licenses/Source.txt` names it by exact address: the kernel's
archive, the commit of Alpine's recipe for each package, and the directory of a dated snapshot of
Debian's archive for each of Debian's and for Docker's libraries. This repository has the kernel's
patches and configuration.

The addresses are other projects' and may stop working, so the file also makes the written offer of
section 3b of the GPL's version 2: a copy to anyone who asks, for three years after the release. Keep
a copy of those sources for each release that holds the bundle until then.

## How it is built

- **The kernel** is built with the SDK's clang and lld, from `allnoconfig` and the architecture's
  fragment, [config/x86_64.config](config/x86_64.config) or
  [config/aarch64.config](config/aarch64.config): what the guest's machine has (virtio-mmio devices,
  and on x86_64 an I/O APIC, the x2APIC and KVM's paravirtual interface, on aarch64 a devicetree,
  PSCI and a GICv3), stolen time, what gives memory back to the host (the balloon, compaction, and
  the memory control group and pressure figures the agent's reclaim uses), swap to zram with LZ4 and
  the multi-gen LRU, virtio-mem and the
  memory hot-plug it grows Linux by, the system image's file
  systems, the disk's and virtio-fs with DAX for the host's shared folders, inotify, BPF and the
  network namespace the agent's socket lookup program is attached to, the parts of nftables that
  queue and reject the connections the agent holds, what Docker's containers
  need (the other namespaces, the control groups Docker limits them with, seccomp, the overlay file
  system and a bridge of virtual Ethernet pairs), DRM's virtio-gpu driver, virtio's sound card, HID
  devices that programs make, with the drivers for game controllers, and on x86_64 what
  [games](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#games) need (32-bit
  programs, `ntsync` and syscall user dispatch), and nothing else, with no modules and no initial
  RAM disk. A build stops when the configuration lacks an option the fragment
  turns on, as when it depends on one left off. The bundle's `Kernel` is `vmlinux` without its
  symbols on x86_64, and `Image` on aarch64.
- **Programs for the build machine**, which the kernel's build runs, are compiled by its own
  clang. On a Mac its own linker links them, and they include headers macOS lacks: musl's `<elf.h>`,
  downloaded, [host](host)'s `<byteswap.h>` and `<endian.h>`, and Linux's own interface, installed
  from the source for the build machine's processor.
- [patches](patches): the x86 kernel is built without objtool, which needs libelf, which macOS
  lacks. Static calls then go through their trampolines, and the checks objtool makes are skipped;
  the mitigations that need it are off. modpost's `uuid_t` is renamed on macOS, whose headers
  define one. Before Linux kills a process for want of memory, and when an allocation has waited
  100 ms for memory to be reclaimed, the virtio-mem driver tells the worker, with a feature of the
  device's that is DesktopOS's own, and waits for the memory the worker lets Linux have. Where there
  is none, and reclaim has found next to nothing for a second, Linux kills a process. It keeps
  4 MB aside for the records of the memory it adds, and memory plugged in goes to the kernel's own
  zones while those are nearly full, as the records of memory plugged in later come from there
  ([memory](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#memory)).
- **The agent** ([agent](agent)) is a static Go program built with the SDK's Go toolchain for Linux,
  with no cgo. It is the guest's first process, at `/usr/lib/desktop/agent`, and speaks [the agent's
  protocol](https://github.com/desktopos/DesktopOS/blob/master/services/vms/agent.md). It
  relays Linux's connections to the host ([the
  network](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#the-network)): it
  routes every address but Docker's bridge's to loopback and loads a BPF program, assembled in
  [steer.go](agent/steer.go), that gives it each connection and datagram for an address that is not
  Linux's own. It brings up an interface that carries nothing, which programs look for to tell whether
  there is a network ([interface.go](agent/interface.go)). It adds an nftables
  table, `desktop`, over netlink, whose rules queue the packet that opens each such connection to it,
  and holds the packet until the host has made the connection, or has it rejected as the host's was
  ([holding.go](agent/holding.go)). While commands run,
  it reads `/proc/net/tcp` and `tcp6` each second for the ports Linux's servers listen on, which the
  host then listens on, and connects the host's connections to them
  ([listening.go](agent/listening.go)). It pulls the images commands run in
  ([environments](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#environments))
  from their registries with Go's HTTP client and Alpine's certificates ([registry.go](agent/registry.go)),
  unpacks their layers on the disk ([unpack.go](agent/unpack.go)), sets them up
  ([environments.go](agent/environments.go)), and runs commands in a mount namespace of each, whose
  root it is ([namespaces.go](agent/namespaces.go)). A command on a terminal whose connection ends as
  the guest is saved keeps the terminal until the same Terminal asks for it again
  ([terminals.go](agent/terminals.go),
  [as the computer stops](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#as-the-computer-stops)).
  It sets the limits programs have
  ([limits.go](agent/limits.go)), gives Linux and each environment the host's time zone
  ([zone.go](agent/zone.go)), and has each environment's fontconfig find the desktop's fonts and
  take its families ([fonts.go](agent/fonts.go),
  [fonts](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#fonts)). It mounts the
  shared folders
  with `dax=inode`, so Linux maps the files the worker marks
  ([mapped files](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#mapped-files)).
  One thread of its own makes again in Linux the changes the host makes in the shared folders, so
  inotify reports them
  ([replay.go](agent/replay.go),
  [changes on the host](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#changes-on-the-host)).
  Where Linux has a GPU, it lets every user open it, mounts the drivers in each environment that can
  load them, and names them to the commands it starts there
  ([graphics.go](agent/graphics.go),
  [the GPU](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#the-gpu)).
  It listens on the sockets a desktop's session has, in `/run/user/1000` and `/tmp/.X11-unix`, which
  every environment has mounted, and starts what serves each when a program connects to it: the
  window bridge, the message bus or the sound server, as the user, in the root
  linux-windows builds ([windows.go](agent/windows.go)).
  It makes a HID device of each of the host's game controllers with `/dev/uhid`, and passes what Linux
  asks of it and sends it to the host ([controllers.go](agent/controllers.go),
  [game controllers](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#game-controllers)).
  In udev's place, it opens each input device to every user, writes what it is to `/run/udev`, which
  every environment has mounted, and tells libudev's listeners of it
  ([devices.go](agent/devices.go)).
  It finds the environments' desktop entries and their icons, which resvg draws where they are
  SVG, tells the worker of them and starts those the host opens
  ([applications.go](agent/applications.go), [icons.go](agent/icons.go),
  [applications](https://github.com/desktopos/DesktopOS/blob/master/services/vms/bridge.md#applications)).
  Run as `xdg-open`, which it is at `/usr/local/bin/xdg-open` in each environment that has nothing
  there, it has the host open a file or an address, and otherwise the environment's own `xdg-open`
  ([links.go](agent/links.go),
  [links and files](https://github.com/desktopos/DesktopOS/blob/master/services/vms/bridge.md#links-and-files)).
  Run as `pkexec`, which it is at `/usr/local/bin/pkexec` in each environment that has nothing there,
  it runs the program with the environment's `sudo`
  ([pkexec.go](agent/pkexec.go),
  [environments](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#environments)).
  Run as `desktop`, which it is at `/usr/local/bin/desktop` in each environment that has nothing there,
  it runs a command on the host ([desktop.go](agent/desktop.go),
  [desktop commands in Linux](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#desktop-commands-in-linux)).
  It serves the Linux user's home to the host on four threads that hold the user's rights
  ([files.go](agent/files.go),
  [Linux files on the host](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#linux-files-on-the-host)).
  It starts Docker's engine for the host's first connection to it and relays each to the engine's
  socket, stops it 30 s after the last connection ends with no container running, watches Docker's
  control group for a running container, and answers containers' name
  lookups at their bridge's address ([docker.go](agent/docker.go),
  [Docker](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#docker)). A
  pressure trigger on `/proc/pressure/memory` wakes it when Linux's processes wait for memory, and
  it tells the worker, which lets Linux grow ([memory.go](agent/memory.go),
  [memory](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#memory)). It makes
  zram Linux's swap as Linux starts, and has Linux compress programs' memory into it when the
  worker asks for memory back
  ([compressing Linux's memory](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#compressing-linuxs-memory)). It
  mounts the disk and the shared folders only once the worker says so, after saving the guest as it
  first starts, and readies Linux to be saved by writing out what Linux has not and dropping its
  caches, the shared folders staying mounted; a resumed guest's agent connects to the worker again
  and reseeds Linux's random number generator from the host's ([saving.go](agent/saving.go),
  [saved guests](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#saved-guests)).
- **The disk's file system** is what `mke2fs` makes on an empty sparse file a terabyte long: ext4
  with 4 KB blocks, a 64 MB journal, two backups of the superblock and flex groups of 1024 groups,
  told the disk reads as zeroes, so it zeroes no inode table or journal, with a fixed UUID and hash
  seed. Its blocks that are not zeroes are kept, gzipped, as `/usr/lib/desktop/disk.gz`, which the
  agent writes to a disk that has no file system ([port.py](port.py) describes the format). The agent
  mounts it without `nosuid`, so `sudo` works in the environments on it.
- **The system image** is Alpine's minirootfs for the architecture as released, with the agent,
  Docker's engine from its static release for the architecture (`dockerd`, `docker-proxy`,
  `docker-init`, `containerd`, `containerd-shim-runc-v2` and `runc`, in `/usr/bin`), the disk's file
  system, `/var/lib/desktop`, where the agent mounts the disk, `/Desktop`, `/User` and `/Volumes`,
  where it mounts the host's shared folders, the host's `/Home` link to `/User/Home`, on x86_64 the
  GPU's drivers in `/usr/lib/desktop/gpu`, the session's root in `/usr/lib/desktop/session`, and an
  `/etc/resolv.conf` naming the agent's DNS server at `127.0.0.53` added, made into an EROFS image
  with 4 KB blocks, no compression and no file's end kept beside its inode, which Linux needs to
  map its files in place. Every file is root's, and times and identity are fixed, so the same files
  make the same image. It is padded to whole 2 MB.

## What doesn't work

- Only TCP and UDP reach the network, through the host, and only TCP servers in Linux can be
  connected to, from the host's loopback.
- Changes to the image's files are not kept: the image is read-only, and what changes is in memory.
  What Linux keeps is on its disk, which holds `/home`.
