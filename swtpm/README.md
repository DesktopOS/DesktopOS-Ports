# swtpm

This port builds [swtpm](../external/swtpm) 0.10 as the `swtpm` bundle, a command that is a TPM 2.0 in
software. [QEMU](../qemu/README.md) gives one to a machine it runs, as Windows 11 wants.

## Building and installing

```sh
./ports.py build swtpm --arch all
./ports.py install swtpm
```

## Running

`swtpm socket` is one TPM, which keeps its state in a directory and serves a socket. The socket has to
be in `/tmp`, the one place
[a socket can have a name](https://github.com/desktopos/DesktopOS/blob/master/services/local-sockets.md):

```sh
mkdir -p tpm
swtpm socket --tpm2 --tpmstate dir=tpm --ctrl type=unixio,path=/tmp/tpm.sock &
qemu -accel desktop -M q35 \
    -chardev socket,id=tpm,path=/tmp/tpm.sock -tpmdev emulator,id=tpm0,chardev=tpm \
    -device tpm-crb,tpmdev=tpm0 ...
```

It ends when the machine does, so it is started again before each run. The directory is the TPM: a
machine whose disk is encrypted to its TPM needs the same one each time. Anyone who can read the
directory can read what the TPM keeps, unless `--key` encrypts it.

`swtpm --help` and `swtpm socket --help` list the options.

## How it is ported

[meson.build](meson.build) builds the program from the sources that upstream's
`src/swtpm/Makefile.am` lists, with [libtpms](../libtpms/README.md) and [GLib](../glib/README.md)
linked statically and the SDK's OpenSSL. Upstream's own build is autotools, whose configure script
needs Autoconf, Automake and Libtool to make.

swtpm reads and writes JSON with json-glib, which needs the parts of GLib that port leaves out.
[src](src) has the calls it makes, over DesktopOS's own JSON library.

The [patch](patches) leaves out two headers the C library does not have.

## What does not work

- `swtpm cuse` and `swtpm chardev`, which serve devices DesktopOS does not have.
- `swtpm_setup`, `swtpm_cert` and the rest of upstream's tools, which are left out. A TPM starts
  without the certificates a manufacturer would give it.
- TPM 1.2.
- Confining the program with `--seccomp`.
