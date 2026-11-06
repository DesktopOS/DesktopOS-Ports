# rsync

This port builds [openrsync](../external/openrsync), the ISC-licensed implementation of the rsync
protocol, at its main branch of 2026-07-29 (`8235c68`), as the `rsync` bundle for aarch64 and
x86_64. It speaks protocol 27, which upstream says works with any rsync that supports it, and
accepts openrsync's subset of rsync's options, which `rsync` with no arguments lists.

It is openrsync rather than rsync itself because rsync's receiving side forks into two processes,
the generator and the receiver, which share the file list and I/O state the fork copies and end
with `kill(SIGUSR2)` to each other. DesktopOS has neither `fork` nor signals between processes.
openrsync runs both halves in one process with an event loop, and forks only to start the remote
shell or a local server, which `posix_spawn` does here.

## Building and installing

```sh
./ports.py build rsync --arch all
```

stages `out/<arch>/rsync`:

```
rsync/rsync                  the program, client and server
rsync/Manifest.json          declares network:internet and network:local, for rsync:// daemons and the ssh it starts
rsync/Licenses/openrsync.txt
```

Upstream's Makefile needs BSD make, so [meson.build](meson.build) builds the objects its `OBJS`
lists, with a `config.h` that upstream's own `configure` writes in the build directory, run with
the SDK's compiler, and `_GNU_SOURCE`, which `config.h` asks for on Linux, whose headers mlibc's
resemble. zlib comes from the SDK. For a QEMU run, with the machine stopped, `./ports.py install
rsync` puts the bundle in the production build's data volume as `/User/Apps/rsync`.

Six [patches](patches) change openrsync:

- [Headers](patches/0001-Build-where-the-C-library-has-no-fts-or-resolver-hea.patch): `<fts.h>`
  only where configure found it, since its replacement is in `config.h`, and no `<resolv.h>` or
  `<arpa/nameser.h>`, which the C library does not have and nothing uses.
- [Starting the other side](patches/0002-Start-the-remote-shell-or-local-server-with-posix_sp.patch):
  on DesktopOS, `main()` starts the remote shell, or for a local transfer the server, with
  `posix_spawnp`, giving it its end of upstream's socket pair as its standard input and output,
  which the child then reads, writes and polls itself
  ([spawn.h](../../DesktopOS/user-include/base/spawn.h)). The local server is this program, by the
  path in `AT_EXECFN`, unless `--rsync-path` names another; a remote one is `rsync` on the remote
  host's `PATH`.
- [`--checksum` when sending a directory](patches/0003-Treat-a-hashed-file-as-hashed-when-sending-a-directo.patch),
  an upstream bug: a file hashed successfully was taken for one that failed, so every file failed
  with `hash_file_by_path: Success`.
- [The rolling checksum](patches/0004-Roll-the-fast-hash-over-signed-bytes-as-hash_fast-co.patch),
  an upstream bug: it rolled over plain `char`, which is unsigned on aarch64, while the block sums
  it is compared with are taken over `signed char`. On aarch64 no block was found away from its
  old offset, so everything after the first change in a file was sent whole.
- [Acknowledgements](patches/0005-Acknowledge-received-files-only-where-writes-are-mul.patch), an
  upstream bug: a client receiving files sent each file's success as a tagged message on writes
  that are not multiplexed, so every pull through a remote shell ended in an assertion (exit 134)
  after writing the files.
- [Modes](patches/0006-Send-modes-with-the-umask-applied-on-DesktopOS.patch): on DesktopOS the
  sender applies its umask (022) to the modes it sends, since `stat` reports 0777 for anything
  writable.

## Running

zsh does not search bundles, so put the bundle on the path, in `/Home/.zshrc` to keep it:

```sh
path=(/User/Apps/rsync $path)
rsync -av /Home/Documents/ /Volumes/Stick/Documents/
rsync -av user@example.com:photos/ /Home/Photos/
rsync -av --no-perms /Home/Projects/ user@example.com:backup/projects/
```

A remote host needs an rsync on its `PATH` (or `--rsync-path`). `ssh` is started by its bare
name, which the Loader resolves to the system's `/Desktop/Apps/ssh`, and has the bundle's
`network:internet` and `network:local` grants, as does everything the bundle starts. `-e` gives
another remote shell, split at spaces. It has no launcher entry: `APPLICATION` is `None`, since a
command run without arguments from the launcher would only print its usage.

## Limitations

- **Modes and owners.** DesktopOS files have no permission bits or owners
  ([the C library](../../DesktopOS/library/README.md#the-c-library)): every file reports as one
  anyone may read and run, and write unless it is read-only. So `-a` (or `-p`) sends 0755 for
  every file and directory, which marks regular files executable on the other side;
  `--no-perms` leaves new files to the receiver's defaults. Received modes, owners and groups (`-p`, `-o`, `-g`) change nothing here.
- **Modification times.** A write into pages of a file that were written since the volume last
  wrote them back does not change the file's modification time. A file changed in place without
  changing its size can then look unchanged to rsync's quick check, size and time, and be
  skipped. `-c` (compare checksums) or `-I` (ignore times) finds it. Times are kept to the second.
- **Not built in openrsync, or missing here:** a daemon (`--daemon`; rsync:// is client only),
  `--remove-source-files`, `--chmod`, ACLs and extended attributes. Hard links (`-H`) and device
  files (`-D`) have nothing to become on DesktopOS, which has neither; neither was tried.
- **Ctrl-C** ends rsync without its cleanup, which can leave a temporary file behind, and cannot
  end the server or ssh it started, since `kill()` reaches only its own process. Not tried.

## Testing

On 2026-10-26, against SDKs and the aarch64 production build of OS commit `68ba2a1c`: `./ports.py
test rsync --arch all` passed. In QEMU on macOS, aarch64 under HVF, started from `qemu-command.txt`
with `-display none` and driven over QMP, a zsh script (not committed) was run from Terminal, and
all of these exited 0 with the copies comparing equal to the source with `toybox cmp`:

- A local `-av` copy of a tree holding an 8 MiB file, then `-aI --no-whole-file --stats` after
  64 KiB of that file was rewritten: 66,792 bytes unmatched, the rest matched.
- A push and a `-c` pull through a stand-in remote shell (`-e "zsh script"`, the script running
  the command it is given, with `--rsync-path` naming the bundle).
- A push and a pull over real ssh to the Mac, through an sshd for the run on its loopback (as
  `tools/run.py` provides for the suite's `useSsh`), with the Mac's `/usr/bin/rsync` as the server.

On 2026-10-24, against SDKs and production builds of OS commit `7d9ad183`, with the other side
started on two pipes rather than the socket pair: `./ports.py test rsync --arch all` passed. It
builds the port; there are no host checks, since upstream's tests are shell
scripts that run a reference rsync. In QEMU 11.1.2 on macOS 27.0.1, started from
`qemu-command.txt` with `-display none` and driven over QMP, a zsh script in `/Home` (not
committed) was run from Terminal with its output in a file, read back from `Data.img` with
`mkdesktopfs.py --read`. On aarch64 and x86_64 alike:

- Local copies with `-av`: files, a directory and a symbolic link, then `--delete` with a changed
  file; a 32 MiB file in 0.13 s on aarch64 (HVF), compared equal with `cmp`.
- A 4 MiB file with 64 KiB rewritten in place, then `-a --no-whole-file` and `-aI
  --no-whole-file`: whichever sent the change sent 65,536 bytes as literal data and matched the
  rest, and the result compared equal. In some runs the first skipped the change, as under
  Limitations.
- Through a stand-in remote shell (`-e "zsh script"`, the script running the command it is given,
  with `--rsync-path` naming the bundle): a push, a pull with `-c`, and a compressed (`-z`) push of
  a changed file, which sent 19 bytes of literal data.
- `ssh` to a closed port and an rsync:// daemon on a closed port: both fail with the connection
  error, exit 255 and 1.

On aarch64, over real ssh to the Mac running the run, through an sshd for the run on its loopback
(as `tools/run.py` provides for the suite's `useSsh`), with the Mac's `/usr/bin/rsync`, Apple's
openrsync (protocol 29), as the server: a push of a tree, a second push adding a file to a pushed
directory, a pull of the tree, and a pull with `-aI --no-whole-file` of a file changed in place,
which sent 65,548 bytes of literal data. All exited 0 and compared equal; the pushed files and
directories were 0755 on the Mac.

Not tried: rsync 3.x as the other side, an rsync:// daemon that answers, anything larger than
32 MiB, and long transfers. The pull failure was also reproduced with openrsync built for macOS
from the unpatched submodule; the rolling checksum's needs an unsigned `char`, which macOS's is
not.

On 2026-11-05, `./ports.py build --all --arch all` built it for both architectures against SDKs
exported from OS commit `7f48d7bd7` (recorded as `a8593a1af4d5-dirty`, the export of its tree before
the commits), whose toolchain is LLVM 23.1.5 and Rust 1.99.1. It was not run against them.
