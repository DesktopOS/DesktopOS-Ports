"""V8's d8 shell, the first step of the Chromium port. See README.md."""

# V8 at the revision Chromium 156.0.8078.47 pins, checked out with gclient as Chromium's own build expects.
GCLIENT = {
    "name": "v8",
    "url": "https://chromium.googlesource.com/v8/v8.git",
    "revision": "392e44423f46d75904da712fadea4c7d5d97967f",
    "custom_deps": {
        # Rust comes from the SDK's toolchain.
        "v8/third_party/rust-toolchain": None,
        # Test data for suites that do not run here yet.
        "v8/test/test262/data": None,
        "v8/test/benchmarks/data": None,
    },
}
BUNDLE = "d8"

# V8 compiles JavaScript and WebAssembly to machine code.
JIT = True

# A command for Terminal, which the launcher has no use for.
APPLICATION = None

# The Chromium port builds for x86_64 alone for now.
ARCHITECTURES = ["x86_64"]


def build(port):
    port.gn(
        ["d8"],
        args={
            "is_debug": False,
            "is_component_build": False,
            "symbol_level": 1,
            # The snapshot is linked into d8, so the bundle is the program alone.
            "v8_use_external_startup_data": False,
            "icu_use_data_file": False,
            # PartitionAlloc has no DesktopOS backend yet; V8 allocates its array buffers with malloc without it.
            "v8_enable_partition_alloc": False,
        },
    )
    port.stage(port.split("d8"), files={"Licenses/V8.txt": port.source / "LICENSE"})
