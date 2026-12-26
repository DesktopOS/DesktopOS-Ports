#!/usr/bin/env python3
"""Generate the checkout's build/rust/std/rules/BUILD.gn from the SDK's standard library.

    chromium/std_rules.py                  for the aarch64 SDK in ../DesktopOS/out/aarch64/sdk
    chromium/std_rules.py --sdk <path>     for another SDK

Chromium compiles the standard library itself from the toolchain's source, with the GN rules gnrt generates for the
library's crates. Upstream's rules are generated from the library of Chromium's own Rust revision; this generates
them from the SDK's, as Chromium's tools/rust/gnrt_stdlib.py does for its own, so they name the files, crates and
features the SDK's release has. Run it in a checkout on its `desktopos` branch after moving the SDK's Rust, and
commit the result as part of the chromium port's patches. See README.md#rust.

Three things differ from gnrt_stdlib.py:

- gnrt's build script asks rustc to describe every target Chromium knows, and the SDK's rustc has LLVM's AArch64
  and x86 backends only, which it needs to describe the others. A wrapper asks the SDK's rustc first and the
  release's own rustc, which has every backend but no DesktopOS targets, for what it cannot describe. That one is
  downloaded from static.rust-lang.org, at the SDK's version, into build/rust-<version>.
- The library is the SDK's, through links at third_party/rust-src, where gnrt_stdlib.py checks Rust out, and at
  third_party/rust-toolchain/lib/rustlib/src/rust, where gnrt lists each crate's files, for the duration.
- gnrt names the sources under //third_party/rust-toolchain, where Chromium's toolchain is. They are rewritten to
  $rust_sysroot, the toolchain the build compiles with, which is that same directory for Chromium's own.

gnrt links the build machine's OpenSSL through crates whose locked releases refuse OpenSSL 4, so its lock file has
their newest while it builds.
"""

from __future__ import annotations

import argparse
import hashlib
import shutil
import stat
import subprocess
import sys
import tarfile
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))
import ports  # noqa: E402

CHECKOUT = ports.GCLIENT / "chromium" / "src"
RULES = CHECKOUT / "build" / "rust" / "std" / "rules" / "BUILD.gn"
RUST_SRC = CHECKOUT / "third_party" / "rust-src"
TOOLCHAIN = CHECKOUT / "third_party" / "rust-toolchain"
GNRT = CHECKOUT / "tools" / "crates" / "gnrt"
INSTALLED = '"//third_party/rust-toolchain/lib/rustlib/src/rust/'
SYSROOT = '"$rust_sysroot/lib/rustlib/src/rust/'

# The SDK's rustc, but for describing a target it cannot, which the release's does.
WRAPPER = """#!/bin/sh
case " $* " in
*" --print=cfg "*) "{sdk}" "$@" 2>/dev/null && exit 0; exec "{release}" "$@" ;;
esac
exec "{sdk}" "$@"
"""


def release_rustc(sdk_rustc: str, version: str) -> Path:
    """build/rust-<version>/bin/rustc: the release's compiler for this machine, unpacked from its rustc component."""
    directory = ROOT / "build" / f"rust-{version}"
    rustc = directory / "bin" / "rustc"
    if rustc.is_file():
        return rustc
    host = subprocess.run([sdk_rustc, "-vV"], capture_output=True, text=True, check=True).stdout
    machine = next(line.split()[1] for line in host.splitlines() if line.startswith("host: "))
    name = f"rustc-{version}-{machine}"
    url = f"https://static.rust-lang.org/dist/{name}.tar.xz"
    archive = ROOT / "build" / f"{name}.tar.xz"
    print(f"Downloading {url}", flush=True)
    with urllib.request.urlopen(url) as response, open(archive, "wb") as destination:
        shutil.copyfileobj(response, destination)
    with urllib.request.urlopen(url + ".sha256") as response:
        expected = response.read().decode().split()[0]
    if hashlib.sha256(archive.read_bytes()).hexdigest() != expected:
        ports.fail(f"{archive} does not match {url}.sha256")
    staging = ROOT / "build" / f"{name}.staging"
    shutil.rmtree(staging, ignore_errors=True)
    with tarfile.open(archive) as tar:
        tar.extractall(staging, filter="data")
    shutil.rmtree(directory, ignore_errors=True)
    shutil.move(staging / name / "rustc", directory)
    shutil.rmtree(staging)
    archive.unlink()
    return rustc


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--sdk", type=Path, default=ROOT.parent / "DesktopOS" / "out" / "aarch64" / "sdk")
    options = parser.parse_args()
    rust = ports.SDK(options.sdk).description["rust"]
    sysroot = Path(rust["rustc"]).parent.parent
    library = sysroot / "lib" / "rustlib" / "src" / "rust"
    if not (library / "library").is_dir():
        ports.fail(f"{library} has no standard library source; build the toolchain again")

    work = ROOT / "build" / "std-rules"
    work.mkdir(parents=True, exist_ok=True)
    wrapper = work / "rustc"
    release = release_rustc(rust["rustc"], rust["identity"]["rust"])
    wrapper.write_text(WRAPPER.format(sdk=rust["rustc"], release=release))
    wrapper.chmod(wrapper.stat().st_mode | stat.S_IXUSR)

    if RUST_SRC.exists() and not RUST_SRC.is_symlink():
        ports.fail(f"{RUST_SRC} is a Rust checkout, not a link this script made; move it away")
    if TOOLCHAIN.exists() and not TOOLCHAIN.is_symlink() and not (TOOLCHAIN / "ports-std-rules").is_file():
        ports.fail(f"{TOOLCHAIN} is a Rust toolchain, not a directory this script made; move it away")
    RUST_SRC.unlink(missing_ok=True)
    RUST_SRC.symlink_to(library)
    shutil.rmtree(TOOLCHAIN, ignore_errors=True)
    installed = TOOLCHAIN / "lib" / "rustlib" / "src" / "rust"
    installed.parent.mkdir(parents=True)
    (TOOLCHAIN / "ports-std-rules").write_text("Made by chromium/std_rules.py while it runs.\n")
    installed.symlink_to(library)
    locked = (GNRT / "Cargo.lock").read_bytes()
    try:
        # depot_tools for `gn format`, which gnrt runs over what it writes.
        environment = dict(ports.depot_tools(), RUSTC=str(wrapper), RUSTC_BOOTSTRAP="1")
        manifest = ["--manifest-path", GNRT / "Cargo.toml"]
        ports.run([sysroot / "bin" / "cargo", "update", *manifest, "openssl", "openssl-sys"], cwd=GNRT, env=environment)
        ports.run(
            [
                sys.executable,
                "tools/crates/run_gnrt.py",
                "--rust-sysroot",
                sysroot,
                "--out-dir",
                work,
                "gen",
                f"--for-std={RUST_SRC.relative_to(CHECKOUT)}",
            ],
            cwd=CHECKOUT,
            env=environment,
        )
    finally:
        (GNRT / "Cargo.lock").write_bytes(locked)
        RUST_SRC.unlink()
        shutil.rmtree(TOOLCHAIN)

    text = RULES.read_text()
    RULES.write_text(text.replace(INSTALLED, SYSROOT))
    print(f"Wrote {RULES.relative_to(ROOT)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
