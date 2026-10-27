# chrome

This port builds Chromium's browser, `//chrome:chrome`, as the `Chromium` bundle: Blink, V8, Viz
and the rest of the content layer, with tabs, the omnibox, history, bookmarks, downloads,
profiles and settings over them, in windows of the OS's compositor, with a renderer and helper
processes of their own. It is the fourth and fifth milestones of the
[Chromium port](../chromium/README.md), built from that port's checkout, where its patches are
(`CHECKOUT` in [port.py](port.py)), with the optional features off. It builds for aarch64 and
x86_64, and on both opens a browser window and loads pages ([results](#results)).

## Building and installing

```sh
../DesktopOS/tools/toolchain.py bindgen     # once, in the OS checkout: bindgen and libclang
./ports.py build chrome --arch aarch64       # or x86_64
```

GN loads only `//chrome:chrome` and what it depends on (`labels` in [port.py](port.py)). The build
is in `build/gclient/chromium/src/out/chrome-<arch>`, and it stages `out/<arch>/Chromium`:

```
Chromium/Chromium                        the program, stripped (359 MB on aarch64, 400 MB on x86_64)
Chromium/resources.pak                   the browser's resources
Chromium/chrome_100_percent.pak          images at each scale
Chromium/chrome_200_percent.pak
Chromium/headless_command_resources.pak  what --headless's commands show
Chromium/locales/en-US.pak               American English, the only locale staged
Chromium/icudtl.dat                      ICU's data
Chromium/snapshot_blob.bin               V8's snapshot
Chromium/Manifest.json                   windows, local and internet networks, stats, jit
Chromium/Licenses/Chromium.txt           Chromium's LICENSE
```

The other locales are built but not staged; together they are 118 MB. The browser falls back to
American English.

With the machine stopped, `./ports.py install chrome --arch <arch>` puts the bundle in the
production build's data volume as `/User/Apps/Chromium`. The launcher lists it as Chromium, and
the first time it is opened the OS asks, on its review sheet, whether to allow what the manifest
declares. From a Terminal it is `/User/Apps/Chromium/Chromium`, which takes Chromium's switches
and a URL; Chromium's logging goes to standard error with `--enable-logging=stderr`. The browser
keeps its profiles in `/User/State/Chromium`.

## Results

On aarch64, built against the SDK of DesktopOS `ea509f64` (staging recorded `ea509f640e75-dirty`)
on 2026-10-27, and run in the production images of DesktopOS `f1f9248f` under
Hypervisor.framework on the Apple silicon Mac, with 4 GB and 4 processors and no window, driven
through QMP:

- Opening Chromium from the launcher showed the OS's review sheet with the five things the
  manifest declares, and Open started the browser.
- The browser opened a window of the compositor, captioned with the page's title and Chromium's
  icon, with the tab strip, the toolbar and the omnibox below it and no caption buttons of its
  own. The new tab page drew, with an infobar saying Google API keys are missing.
- Typing `example.com` in the omnibox loaded the page from the internet, with its Arabic,
  Chinese and Cyrillic text shaped and drawn.
- The profile in `/User/State/Chromium` lasted from one boot to the next: after a machine was
  stopped by quitting QEMU, the next start offered to restore its pages.

Again on aarch64, after the patches changed, built against the same SDK on 2026-10-27 and run in
production images built from DesktopOS `b1fa6058`'s working tree, which held another change to the
kernel in progress: the browser started from the launcher and loaded `example.com` as before, and
`ps` in a Terminal listed eight Chromium processes. With the Terminal opened beside it, the
Terminal's text covered Chromium's half of the screen as well as its own, under Chromium's caption,
and a click there went to the Terminal. Whether that is Chromium's, the Terminal's or the
compositor's doing was not found.

On x86_64, built against the SDK of DesktopOS `f1f9248f` on 2026-10-27, and run in the
production images of DesktopOS `b1fa6058` under QEMU's TCG with the build's Haswell CPU, 4 GB and
4 processors, driven the same way: the launcher listed Chromium with its icon, the review sheet
asked for the same five things, and Open started the browser. Its window, caption icon, tab
strip, omnibox and new tab page were drawn as on aarch64 when the screen was next looked at, 90
seconds later. Typing `example.com` in the omnibox loaded the page, with its Arabic, Chinese and
Cyrillic text drawn. The log had no crash.

On neither architecture were clicks in the browser, menus, more than one tab, settings,
downloads, sign-in or file dialogs tried. The aarch64 log has Chromium's notes about what
DesktopOS's Ozone platform and base do not implement (the screen saver and idle time, modal
windows, the battery, resident page counts), a missing `liboptimization_guide_internal.so` that
Chromium only loads if it is there, and WebRTC's complaint that it cannot count processors.

## How it is ported

The patches are the chromium port's: those in [patches/src](../chromium/patches/src) from
`0016` on, and one in each of ANGLE, BoringSSL, Dawn, FFmpeg, libaom, libjpeg-turbo, libvpx and
WebRTC, are for the content layer and the browser
([how it is ported](../chromium/README.md#how-it-is-ported) covers base and Mojo). The window
system is a native Ozone platform, `ui/ozone/platform/desktopos`, and the rest follows Fuchsia
where DesktopOS is like it and Linux where it is a Unix:

- **Windows.** The Ozone platform opens a compositor window for each platform window. One thread
  per process runs the OS's coroutine executor, which owns those windows; Chromium's threads post
  work to it, and it posts configuration, input and closing back to the UI thread. A top-level
  window opens tiled. The window's logical size and scale give its bounds in pixels, and the
  screen is the window's, since the window protocol cannot be asked about the output. Views runs
  over desktop Aura and `DesktopWindowTreeHostPlatform`, as on Fuchsia. A browser window is an
  ordinary window of the Ozone platform, in a frame the compositor draws with the title, the
  icon and the buttons. The browser draws the tab strip and toolbar inside it, with no caption
  buttons or frame edge of its own, and has no system menu.
- **Popups.** A menu, a `<select>` list, a bubble or a tooltip is an anchored popup of the tiled
  window that owns it, open while Chromium shows it, at its bounds relative to that window and
  below the rectangle it was opened from when Chromium gives one; the compositor may move it to
  fit. A popup cannot be moved or resized, so one given new bounds opens again. A menu's or a
  `<select>` list's keys go to its owner, where Chromium looks for them, and the owner stays
  active while its popup has the focus. A press that dismisses a popup is dropped with its
  release. A window Chromium asks to be translucent, such as a menu with rounded corners, is.
- **Drawing** is in software. The platform's canvas keeps Viz's frame in a bitmap and copies what
  changed into the window's buffer, redrawing what a reused buffer lacks from its age and a history
  of damage. One frame is in flight at a time, acknowledged once the compositor has it. Only the
  browser process has a connection to the compositor, so Viz runs there: the browser turns on
  `--in-process-gpu` and `--disable-gpu` for itself.
- **Input.** Keys arrive by name and become DomCodes, with the modifiers tracked and the text from
  the key's character, through Ozone's minimal input method. Pointer buttons, motion and wheel
  steps become Chromium's events. A window holds pointer capture until it releases it, another
  window takes it, or it stops being active. Cursors are those of the OS's Cursors icon set
  nearest to Chromium's (arrow, text, busy and four resize cursors), or pictures for custom ones.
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
  ([how it is ported](../chromium/README.md#how-it-is-ported)), so the bundle runs on DesktopOS
  `32ed4a07` and later.
- **Memory.** Every process allocates its shared memory itself, whatever its sandbox, rather than
  through Mojo's broker. ArrayBuffers live in a PartitionAlloc pool inside V8's sandbox, which
  PartitionAlloc commits and frees with `mprotect`, `madvise` and `mmap`; V8 lends each reservation
  it makes to the C library, through a handle without `kExecute` for the sandbox, so those calls
  reach it ([lent reservations](../../DesktopOS/library/README.md#the-c-library)).
- **Rust.** Chromium calls Rust through Crubit's bindings, which the port builds with the SDK's
  Rust ([Rust](../chromium/README.md#rust)).
- **Paths.** The profile directory is `/User/State/Chromium`, the program's state directory, and the
  cache is in the profile. Documents, downloads, music, pictures and videos are folders of those
  names in the home directory, Linux's choices when XDG names none.
- **Saved passwords and cookies** are encrypted with the fixed key Chromium's POSIX key provider
  holds, which Linux falls back to without a key store. It hides them from a casual reader of the
  files, not from anyone who can read them.
- **Notifications** are shown by the browser's own message center: DesktopOS has no notification
  service for a program to post to.
- **The process singleton** is Linux's, a local socket in `/tmp` and links in the profile, without
  its check that the socket's directory is the user's alone: DesktopOS has no owners or permission
  bits ([the C library](../../DesktopOS/library/README.md)).
- **Crash reports.** Crashpad has no DesktopOS backend. The crash reporter's functions keep no
  reports and upload none, and Crashpad is not built.

`//chrome` chooses desktop behavior through lists of platforms that name Windows, macOS and Linux;
DesktopOS joins those lists where it shares the behavior, such as the browser window, the tab
strip, profiles, sign-in and the settings pages, and has its own files where Linux's integrate
with the desktop through XDG, D-Bus or GTK.

Turning an optional feature off needs the browser's sources to be built without it. These are
guarded on their build flags where upstream did not: PDF and printing, the watermark, What's New
in the first-run flow, Legacy Browser Support, the app settings and updater pages and the
on-device translation internals page. Others cannot be turned off without changing much of
`//chrome`, so they are on for DesktopOS by the defaults in the `.gni` files that declare them:
Dice sign-in, supervised users, the certificate manager's page, the WebUI new tab page and history,
the screen AI service's client, on-device translation, Compose, Chrome's message-center
notifications, and the enterprise data controls, cache encryption, cloud content analysis, proxy
and client certificates.

## Limitations

These are limitations of the build; those not named in the [results](#results) have not been
checked in a running browser.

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
  have no outline, so a white menu over a white page shows only its items.
- **Audio** plays to nothing, and capture is silence: there is no Chromium backend over the
  OS's audio service.
- **Opening files and links.** Opening a download, showing it in its folder and opening a link in
  another program do nothing: DesktopOS's Open service is not used yet.
- **Web apps** install into the browser only. DesktopOS has no way for a program to add a launcher
  entry, a file handler or a program started at login for another, so installing reports success
  and adds none of them. Desktop shortcuts are not made.
- **No status tray.** Background apps and capture indicators have no icon in the shell's bar.
- **File icons.** Every file in the downloads list has the browser's generic icon.
- **Device signals.** The enterprise device signals report no serial number, model, MAC addresses,
  screen lock, disk encryption, DNS servers or firewall.
- **Processor times.** `chrome.system.cpu` reports none.
- **Removable storage.** `chrome.imageWriterPrivate` lists no devices.
- **Proxy settings.** The settings page's link to the system's proxy settings does nothing.
- **Locales.** Only American English is staged.
- **Google services.** The build has no Google API keys, so sync, translation, safe browsing's
  lookups and the other services that need them are off, and an infobar says so.

## Next steps

This section is a proposal, in order:

1. Try the fundamentals by hand: tabs, menus and bubbles, settings, history, bookmarks and a
   download.
2. Supply the services the browser now goes without: file dialogs and opening files and links
   over the OS's Open service, a key store for saved passwords and cookies, the clipboard, a
   status icon in the shell's bar, and crash reports.
3. Confine the renderers ([the plan](../chromium/README.md#proposed-milestones)).
4. Show that shared buffers are released when a frame or a renderer goes away, and that a
   crashed child is cleaned up after, which milestone 4 asks for.
