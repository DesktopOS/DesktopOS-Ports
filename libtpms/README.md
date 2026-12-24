# libtpms

This port builds [libtpms](../external/libtpms) 0.10, a TPM 2.0 as a library, for the ports that link
it, such as [swtpm](../swtpm/README.md). It is a library and makes no bundle: a port's recipe asks for
it with `port.other("libtpms")`, passes its `prefix` where it configures, and adds
`libtpms.recipe.licenses(libtpms)` to the files it stages.

`./ports.py build libtpms` builds it alone.

## How it is ported

[meson.build](meson.build) builds a static library into the port's prefix from the sources that
upstream's `src/Makefile.am` lists, with the SDK's OpenSSL for its cryptography. Upstream's own build
is autotools, whose configure script needs Autoconf, Automake and Libtool to make.

The [patch](patches) takes the byte order from `endian.h`.

## What does not work

- TPM 1.2, which is left out.
