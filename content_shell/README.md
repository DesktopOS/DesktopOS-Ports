# content_shell

This port builds Chromium's `content_shell` as the `ContentShell` bundle: Blink, V8, Viz and the
rest of the content layer, in a window of the OS's compositor, with a renderer and helper
processes of their own. The window is content_shell's Views shell, as on Linux: Back, Forward,
Refresh and Stop buttons and an address field above the page. It is a test shell, not a browser:
one page per window, with no tabs, history, bookmarks or settings. Chromium's own browser,
`//chrome`, is a later step ([below](#toward-chromes-browser)). It is the fourth milestone of the [Chromium port](../chromium/README.md),
built from that port's checkout, where its patches are (`CHECKOUT` in [port.py](port.py)). The
port builds for aarch64 and x86_64; it has been run mostly on aarch64, and on x86_64 once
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
ContentShell/Manifest.json                       windows, local and internet networks, stats, jit
ContentShell/Licenses/Chromium.txt               Chromium's LICENSE
```

For a QEMU run, with the machine stopped, `./ports.py install content_shell --arch aarch64` puts
it in the production build's data volume as `/User/Apps/ContentShell`. The launcher lists it as
Content Shell. From Terminal, it takes a URL:

```sh
/User/Apps/ContentShell/ContentShell file:///User/Home/page.html
```

In the window, Enter in the address field loads what it holds, with `http://` added to text
that names no scheme. F5 reloads.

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
| From the launcher, and from Terminal | none | Content Shell started from the launcher with four processes. The local page rendered as above, and `https://example.com/` fully, with its Arabic and Cyrillic text; its Chinese line came out as missing-glyph boxes, since no installed font has those characters. |
| Fonts, from Terminal | none | Against DesktopOS `19b00bd7`: a local page set in Times New Roman, Arial and Courier New, the generic families and Noto Sans at weights 300 to 900, drew in Tinos, Arimo, Cousine and Noto Sans with real bold and italic faces. 直 in spans marked `ja`, `zh-Hans`, `zh-Hant`, `zh-HK` and `ko` took the regional faces, and Japanese, Chinese, Korean, Hebrew, Arabic (joined), Devanagari, Thai, Tamil, Bengali, Armenian, Georgian and Ethiopic text, symbols, a color emoji and a MathML fraction all drew. |
| x86_64, from Terminal | none | Against DesktopOS `19b00bd7`, under QEMU's TCG with the build's Haswell CPU and 4 GB: a local page with baseline, progressive and 4:4:4 JPEGs, decoded by libjpeg-turbo's x86 SIMD, drew all three correctly, and the window's caption and the bar showed Content Shell's icon. |
| Views shell, from Terminal | none | aarch64, against DesktopOS `7d9ad18349a3`, on 2026-10-25: the toolbar and address field above the page, which showed the page's URL. A link and Back moved between two local pages, enabling and disabling Back and Forward, with the caption following each page's title, and the page took clicks again after Back. A `<select>` list opened below the element, and a click or the arrow keys and Enter picked from it. Right-clicking a text field in the page opened content_shell's context menu (Inspect Element), and right-clicking the address field the field's own menu (Undo, Cut, Copy, Paste, Delete, Select all), both closed by Escape. A URL typed into the address field, after Ctrl+A, loaded with Enter. |
| Media, and Google, from Terminal | none | Against DesktopOS `32ed4a07`, with the system's libraries: a WebP image (libwebp), an animated AVIF (dav1d, through CrabbyAvif), an AV1 WebM video playing (dav1d), its frame drawn into a canvas and read back, and an Opus WebM decoded by WebAudio (opus; two channels, 2.73 s). `https://www.google.com/` rendered whole. Chromium offered `gzip, deflate, br, zstd` and Google answered with gzip, so brotli and zstd were not exercised over the network. |
| Statistics, from Terminal | none | aarch64, built against the SDK of DesktopOS `ea509f64` and run in the production images of `f1f9248f` on 2026-10-26: Google rendered, and the Loader started the statistics service for the shell's `statvfs` without refusing it. |

The first three runs passed `--disable-gpu`, `--in-process-gpu` and `--no-sandbox` by hand. The
last two ran the shell as the launcher does, which sets the first two itself. Without
`--no-sandbox` Chromium counts a renderer as sandboxed, though DesktopOS confines none, and two
things changed that only a sandboxed renderer met: shared memory is allocated directly, as on
Fuchsia, rather than through Mojo's broker for Linux's seccomp, and pages that made an ArrayBuffer
stopped the renderer, which showed as a blank page, until V8 lent its sandbox to the C library
([how it is ported](#how-it-is-ported)).

Not yet demonstrated, of the milestone: release of shared buffers when a frame or a renderer
goes away, and cleanup after a child crashes. On x86_64 only JPEG decoding has been looked at.

## How it is ported

The patches are in the chromium port ([how it is ported](../chromium/README.md#how-it-is-ported)
covers base and Mojo); those from `0016` to `0033` in [patches/src](../chromium/patches/src), and one in each
of ANGLE, BoringSSL, Dawn, FFmpeg, libaom, libjpeg-turbo, libvpx and WebRTC, are for content. The window system is
a native Ozone platform, `ui/ozone/platform/desktopos`, and the rest follows Fuchsia where
DesktopOS is like it and Linux where it is a Unix:

- **Windows.** The Ozone platform opens a compositor window for each platform window. One thread
  per process runs the OS's coroutine executor, which owns those windows; Chromium's threads post
  work to it, and it posts configuration, input and closing back to the UI thread. A top-level
  window opens tiled. The window's logical size and scale give its bounds in pixels, and the
  screen is the window's, since the window protocol cannot be asked about the output. The page's
  title is the window's caption.
- **Popups.** A menu, a `<select>` list, a bubble or a tooltip is an anchored popup of the tiled
  window that owns it, open while Chromium shows it, at its bounds relative to that window and
  below the rectangle it was opened from when Chromium gives one; the compositor may move it to
  fit. A popup cannot be moved or resized, so one given new bounds opens again. A menu's or a
  `<select>` list's keys go to its owner, where Chromium looks for them, and the owner stays
  active while its popup has the focus. A press that dismisses a popup is dropped with its
  release. A window Chromium asks to be translucent, such as a menu with rounded corners, is.
- **The shell** is content_shell's Views shell, as on Linux, Windows and Fuchsia, so the toolbar
  and its menus are Views controls in the same window as the page.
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
- **Fonts** come from the OS's own font manager ([its Skia port](../../DesktopOS/ports/skia/README.md#text)),
  compiled against Chromium's Skia from the SDK's `share/skia/fonts.cpp`: the person's fonts in
  `/User/Fonts`, then the system's in `/Desktop/Fonts`. Its aliases give Times New Roman, Arial
  and Courier New, Chromium's defaults for the generic families, to Tinos, Arimo and Cousine, and
  its fallback follows the page's language, so Han characters take the forms of the language the
  page declares. Its typefaces are FreeType's rather than Fontations', so Chromium's FreeType keeps
  COLR color layers for the system's COLRv1 emoji. Blink and gfx take fonts through Skia alone, as
  on Fuchsia.
- **Networking.** Names are resolved by the system through `getaddrinfo`, certificates are checked
  against the Chrome Root Store alone, and network changes are not followed.
- **System libraries.** zstd, brotli, libwebp, dav1d and opus are the system's, in
  `/Desktop/Libraries`, rather than Chromium's copies
  ([the checkout](../chromium/README.md#how-it-is-ported)), so the bundle runs on DesktopOS
  `32ed4a07` and later.
- **Memory.** Every process allocates its shared memory itself, whatever its sandbox, rather than
  through Mojo's broker. ArrayBuffers live in a PartitionAlloc pool inside V8's sandbox, which
  PartitionAlloc commits and frees with `mprotect`, `madvise` and `mmap`; V8 lends each reservation
  it makes to the C library, through a handle without `kExecute` for the sandbox, so those calls
  reach it ([lent reservations](../../DesktopOS/library/README.md#the-c-library)).
- **Rust.** Chromium calls Rust through Crubit's bindings, which the port builds with the SDK's
  Rust ([Rust](../chromium/README.md#rust)). On 2026-10-26, on aarch64 built against the SDK of
  DesktopOS `8f2aa3c6`, a page that loaded fonts through `FontFace`, which Blink checks in Rust,
  loaded Arimo and rejected a copy with all but its first 200 bytes randomized.

## Limitations

- **No sandbox.** Every child runs with the browser's authority. Confining renderers is a
  [restricted launch](../../DesktopOS/library/loader.md#restricted-launch) per process type, which
  nothing asks for yet.
- **No GPU.** Viz draws in software in the browser process; there is no GPU process, and WebGL and
  WebGPU are unavailable.
- **Fonts.** No installed family stands in for Chromium's `cursive` and `fantasy` defaults,
  Script and Impact. Chinese, Japanese and Korean have a regular weight only, so their bold is
  Skia's emboldened outline.
- **Desktop integration.** No clipboard shared with other programs, no drag and drop, no file
  dialogs, no dead keys or input methods, and no hand cursor, which the Cursors icon set lacks.
- **Popups.** The compositor has no nested popups, so a popup opened from a popup, such as a
  submenu or a tooltip over a menu, is not shown, and a window has one popup at a time. Menus
  have no outline, so a white menu over a white page shows only its items. Tooltips have not been
  tried: no control in the shell has one.
- **Audio** plays to nothing, and capture is silence: there is no Chromium backend over the
  OS's audio service.
- **Crash reports.** Crashpad has no DesktopOS backend, so the shell has no crash reporter.

The log carries two known complaints: Chromium's in-memory LevelDB is given a directory it
cannot use, and WebRTC has no way to count processors.

## Toward Chrome's browser

This section is a proposal. Chromium's browser, `//chrome:chrome`, is what has tabs, the omnibox,
history, bookmarks, downloads, profiles and settings. Its interface is Views, which this port
now builds and runs, with the Ozone platform's popups for its menus and bubbles. The rest of it
is not ported:

- **Platform conditions.** `chrome/` and `components/` choose platform code in about 650
  `is_linux` conditions in their GN files and 2,000 `BUILDFLAG(IS_LINUX)` ones in their C++,
  outside tests (counted in the pinned checkout on 2026-10-25). Each is a choice between desktop
  behavior DesktopOS shares, such as the browser's window and tab strip, and Linux integration it
  does not have, such as D-Bus, GTK and Qt themes, the Linux sandbox and NSS. `gn gen` for
  `//chrome:chrome` stops at the first of them, `assert(enable_supervised_users)` in
  `chrome/renderer/BUILD.gn`.
- **Services with no DesktopOS backend:** the key store for saved passwords and cookies
  (`OSCrypt`, which uses the Secret Service or KWallet on Linux), the process singleton that hands
  a second launch to the running browser, file dialogs over the OS's Open service, notifications,
  a shared clipboard, crash reports and the renderer sandbox.

A proposed order: generate the build with the optional features off; start the browser process
and show a window with a tab and the omnibox; keep a profile across restarts; then add the
integrations above one at a time.
