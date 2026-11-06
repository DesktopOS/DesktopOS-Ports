# eza

This port builds [eza 0.23.5](../external/eza), a replacement for `ls` written in Rust, as the
`eza` bundle for aarch64 and x86_64, with upstream's own cargo build through the SDK's
`desktop-cargo` (see [Rust ports](../README.md#rust-ports)).

## Building and installing

```sh
./ports.py build eza --arch all
```

stages `out/<arch>/eza`:

```
eza/eza                  the program
eza/Licenses/eza.txt     upstream's LICENSE.txt
```

For a QEMU run, with the machine stopped, `./ports.py install eza` puts it in the production
build's data volume as `/User/Apps/eza`. In Terminal, run it as `/User/Apps/eza/eza`, since zsh
does not search bundles.

It is built without upstream's default `git` feature, which builds libgit2 and nothing here
ports yet, so the `--git` column and `--git-ignore` are not there. Its crates need the patches in
[crates](../crates) for chrono, errno, rustix and uzers.

## What was tried

Last built against DesktopOS 0192dfa (`ports.py build eza --arch all`). On 2026-10-17, on the test
builds of both architectures, run by the suite with its output captured rather than on a
terminal:

- `eza --version`, `eza -la --time-style=long-iso`, `eza -T -L 2`, `eza -l --sort=size --reverse`
  and `eza --long --group --header` printed what `ls` would have: permissions, sizes, the user
  and group names from the C library, and dates (the sorted and headed listings on aarch64 only);
- `eza -l /dev` listed the character devices with their device numbers;
- under `TZ=America/New_York`, times were in EDT, as the C library's `date` said, through the
  chrono patch.

Not tried yet: a terminal, so colors, the column layout to the window's width, and `--icons`,
whose glyphs need a font that has them.

On 2026-10-19, `./ports.py build --all --arch all` and `./ports.py test --all --arch all` passed
against SDKs exported from OS commit `e3de0de1`, the first that opens applications from the desktop
with a narrowed file view. It was not run.

On 2026-11-05, `./ports.py build --all --arch all` built it for both architectures against SDKs
exported from OS commit `7f48d7bd7` (recorded as `a8593a1af4d5-dirty`, the export of its tree before
the commits), whose toolchain is LLVM 23.1.5 and Rust 1.99.1. It was not run against them.
