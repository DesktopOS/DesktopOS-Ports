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
build's data volume as `/User/Apps/eza`. In Terminal it is `eza`, on the path as
[every installed bundle is](../README.md#installing).

It is built without upstream's default `git` feature, which builds libgit2 and nothing here
ports yet, so the `--git` column and `--git-ignore` are not there. Its crates need the patches in
[crates](../crates) for chrono, errno, rustix and uzers.

## Not tried

A terminal: colors, the column layout to the window's width, and `--icons`, whose glyphs need a font
that has them.
