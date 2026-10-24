# content_shell

This port builds Chromium's `content_shell` as the `ContentShell` bundle: Blink, V8, Viz and the
rest of the content layer, in a window of the OS's compositor, with a renderer and helper
processes of their own. It is the fourth milestone of the [Chromium port](../chromium/README.md),
built from that port's checkout, where its patches are (`CHECKOUT` in [port.py](port.py)). The
port builds for aarch64 and x86_64; it has been built and run on aarch64 alone so far
([results](#results)).

## Building and installing

```sh
../DesktopOS/tools/toolchain.py bindgen     # once, in the OS checkout: bindgen and libclang
./ports.py build content_shell --arch aarch64
```

GN loads only `//content/shell:content_shell` and what it depends on (`labels` in
[port.py](port.py)). The build is in `build/gclient/chromium/src/out/content_shell-aarch64`, and
it stages `out/aarch64/ContentShell`:

```
ContentShell/ContentShell                        the program, stripped (264 MB)
ContentShell/content_shell.pak                   its resources, every pack it builds in one
ContentShell/icudtl.dat                          ICU's data
ContentShell/snapshot_blob.bin                   V8's snapshot
ContentShell/Libraries/libtest_trace_processor.so  linked by content_shell's web test support
ContentShell/Manifest.json                       windows, local and internet networks, jit
ContentShell/Licenses/Chromium.txt               Chromium's LICENSE
```

For a QEMU run, with the machine stopped, `./ports.py install content_shell --arch aarch64` puts
it in the production build's data volume as `/User/Apps/ContentShell`. The launcher lists it as
Content Shell. From Terminal, it takes a URL:

```sh
/User/Apps/ContentShell/ContentShell file:///User/Home/page.html
```

On DesktopOS the shell always runs Viz in the browser process and draws in software, as if given
`--in-process-gpu --disable-gpu` ([how it is ported](#how-it-is-ported)). Other switches select
other configurations:

- `--single-process` runs the renderer and the helpers as threads of the browser process.
- `--ozone-platform=headless --ozone-dump-file=<directory>` draws into PNG files in that
  directory rather than a window.

Chromium's logging goes to standard error with `--enable-logging=stderr`.

## Results

Built against the aarch64 SDK of DesktopOS `8a60aae5` (staging recorded `9e6b63e0-dirty`, its
parent with those changes), and run in its production images on 2026-10-24. QEMU ran the build's `qemu-command.txt` under
Hypervisor.framework on the Apple silicon Mac, with 4 GB and 4 processors and no window, driven
through QMP: keys typed into Terminal, pointer events, and screenshots. The page was a local
file with colored boxes, a gradient, a canvas, an SVG, a text field with `autofocus`, and a box
that logged clicks and wheel events, with every event logged to the console.

| Configuration | Switches | What it showed |
|---|---|---|
| Headless, one process | `--single-process --ozone-platform=headless --ozone-dump-file=… --disable-gpu --no-sandbox` | The page drawn correctly into an 800×600 PNG. |
| Native window, one process | `--single-process --disable-gpu --no-sandbox` | The page in a tiled window, its title as the caption, laid out again as the window resized (1274×905 logical pixels at scale 2). Clicks, wheel steps and typing in the field reached the page once it was clicked. |
| Native window, several processes | `--in-process-gpu --disable-gpu --no-sandbox` | Five `ContentShell` processes: the browser, a renderer and three helpers. The page took typing from the start ("Typed at once." in the autofocused field), and clicks and wheel steps. Super+Enter made the window full screen, and the page logged a resize to 1280×960 and back to 1274×905 when it returned. |
| From the launcher, and from Terminal | none | Content Shell started from the launcher with four processes. With no URL it opens `https://www.google.com/`, whose title arrived but whose page stayed blank for a minute. The local page rendered as above, and `https://example.com/` fully, with its Arabic and Cyrillic text; its Chinese line came out as missing-glyph boxes, since no installed font has those characters. |

The first three runs passed `--disable-gpu`, `--in-process-gpu` and `--no-sandbox` by hand. The
last ran the shell as the launcher does, which sets the first two itself; it needs no
`--no-sandbox`, since no child is sandboxed on DesktopOS.

Not yet demonstrated, of the milestone: release of shared buffers when a frame or a renderer
goes away, cleanup after a child crashes, and the x86_64 build.

## How it is ported

The patches are in the chromium port ([how it is ported](../chromium/README.md#how-it-is-ported)
covers base and Mojo); those after `0015` in [patches/src](../chromium/patches/src), and one in each
of ANGLE, BoringSSL, Dawn, FFmpeg, libaom, libvpx and WebRTC, are for content. The window system is
a native Ozone platform, `ui/ozone/platform/desktopos`, and the rest follows Fuchsia where
DesktopOS is like it and Linux where it is a Unix:

- **Windows.** The Ozone platform opens a compositor window for each platform window. One thread
  per process runs the OS's coroutine executor, which owns those windows; Chromium's threads post
  work to it, and it posts configuration, input and closing back to the UI thread. Windows open
  tiled. The window's logical size and scale give its bounds in pixels, and the screen is the
  window's, since the window protocol cannot be asked about the output. The page's title is the
  window's caption.
- **Drawing** is in software. The platform's canvas keeps Viz's frame in a bitmap and copies what
  changed into the window's buffer, redrawing what a reused buffer lacks from its age and a history
  of damage. One frame is in flight at a time, acknowledged once the compositor has it. Only the
  browser process has a connection to the compositor, so Viz runs there; the shell turns on
  `--in-process-gpu` and `--disable-gpu` for itself on DesktopOS.
- **Input.** Keys arrive by name and become DomCodes, with the modifiers tracked and the text from
  the key's character, through Ozone's minimal input method. Pointer buttons, motion and wheel
  steps become Chromium's events. Cursors are those of the OS's Cursors icon set nearest to
  Chromium's (arrow, text, busy and four resize cursors), or pictures for custom ones.
- **Processes.** There is no fork, so no zygote: each child is the program launched afresh with
  `posix_spawn`, the Mojo endpoint and shared files mapped to Chromium's global descriptors.
- **Fonts** come from Skia's directory font manager over `/Desktop/Fonts`, and Blink and gfx take
  them through Skia alone, as on Fuchsia.
- **Networking.** Names are resolved by the system through `getaddrinfo`, certificates are checked
  against the Chrome Root Store alone, and network changes are not followed.
- **Rust.** Chromium calls some Rust code through Crubit, which needs Chromium's own Rust
  toolchain, where the port builds with the SDK's. Those callers take C++ paths
  ([below](#limitations)).

## Limitations

- **No sandbox.** Every child runs with the browser's authority. Confining renderers is a
  [restricted launch](../../DesktopOS/library/loader.md#restricted-launch) per process type, which
  nothing asks for yet.
- **No GPU.** Viz draws in software in the browser process; there is no GPU process, and WebGL and
  WebGPU are unavailable.
- **No Crubit.** Web Bundles fail to parse, fonts with Incremental Font Transfer patch maps are
  not patched, and CBOR is parsed in C++. Building with Chromium's Rust toolchain, with a standard
  library built from source, would bring these back; the port has not tried it.
- **Fonts.** The person's own fonts in `/User/Fonts` are not read, and the generic families are
  not mapped onto the installed fonts: `sans-serif` comes out in a monospaced font. No installed
font covers Chinese, Japanese or Korean.
- **Desktop integration.** No clipboard shared with other programs, no drag and drop, no file
  dialogs, no dead keys or input methods, and no hand cursor, which the Cursors icon set lacks.
- **Audio** plays to nothing, and capture is silence: there is no Chromium backend over the
  OS's audio service.
- **Crash reports.** Crashpad has no DesktopOS backend, so the shell has no crash reporter.
- **Pages from the network** load over HTTP and HTTPS, but Google's home page stays blank once its
  title arrives. Why has not been looked into.

The log carries two known complaints: Chromium's in-memory LevelDB is given a directory it
cannot use, and WebRTC has no way to count processors.
