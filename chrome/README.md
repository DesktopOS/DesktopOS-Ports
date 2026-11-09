# chrome

This port builds Chromium's browser, `//chrome:chrome`, as the `Chromium` bundle: Blink, V8, Viz
and the rest of the content layer, with tabs, the omnibox, history, bookmarks, downloads,
profiles and settings over them, in windows of the OS's compositor, with a renderer and helper
processes of their own. It is the fourth and fifth milestones of the
[Chromium port](../chromium/README.md), built from that port's checkout, where its patches are
(`CHECKOUT` in [port.py](port.py)), with the optional features off but for the patented codecs.
It builds for aarch64 and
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
Chromium/Manifest.json                   windows, local and internet networks, audio, stats, open, jit, Downloads
Chromium/Licenses/Chromium.txt           Chromium's LICENSE
```

The other locales are built but not staged; together they are 118 MB. The browser falls back to
American English.

With the machine stopped, `./ports.py install chrome --arch <arch>` puts the bundle in the
production build's data volume as `/User/Apps/Chromium`. The launcher lists it as Chromium, and
the first time it is opened the OS asks, on its review sheet, whether to allow what the manifest
declares that a person is asked about: the internet, the local network, the GPU and writing its
downloads folder. From a Terminal it is `/User/Apps/Chromium/Chromium`, which takes Chromium's switches
and a URL; Chromium's logging goes to standard error with `--enable-logging=stderr`. The browser
keeps its profiles in `/User/State/Chromium`.

## Results

On 2026-10-27, on aarch64 (built against the SDK of DesktopOS `ea509f64`) and on x86_64 (built
against the SDK of `f1f9248f`, run under QEMU's TCG with the build's Haswell CPU), the browser
opened from the launcher after the review sheet, drew its window with the tab strip, the omnibox
and the new tab page, and loaded `example.com` from the internet with its Arabic, Chinese and
Cyrillic text drawn. On aarch64 the profile in `/User/State/Chromium` lasted from one boot to the
next.

On 2026-10-28 the browser's fundamentals were tried on aarch64, under Hypervisor.framework on the
Apple silicon Mac with 4 GB and 4 processors and no window, driven through QMP, in the production
images of DesktopOS `9a7409f2` and later `d5a75f40`. The first pass ran the bundle built on
2026-10-27; the second, a bundle built against the SDK of `9a7409f2` (recorded as `b4d4e786-dirty`,
the export of its tree before the commit) with the storage, file dialog and downloads changes
described above, on a fresh data volume.

- **Clicks and keys.** Clicks reached the page (a link on `example.com` loaded IANA's page) and the
  browser's own UI: the omnibox, back, a tab, the app menu, a bubble's close button, the sad
  tab's Reload and the download button. Ctrl+T, Ctrl+W, Ctrl+N, Ctrl+Shift+W, Ctrl+D, Ctrl+H and
  Ctrl+L did what they do elsewhere.
- **Resizing.** With a Terminal moved into the right half of the screen (Super+Shift+Right), the
  browser took the left half and laid its pages out again at the new width.
- **Tabs and windows.** A second tab opened its own renderer. A second window, like any new window,
  became a tab of the focused window's stack ([windows](../../DesktopOS/services/windows.md)).
  The same placement explains what the 2026-10-27 run saw, the Terminal's text across "Chromium's
  half" of the screen: the Terminal opened as the second tab of the browser's stack, which divides
  the caption between the two tabs and shows one window over the whole stack.
- **Menus and bubbles.** The app menu, a `<select>` list in Settings, the bookmark bubble, the
  download bubble and the "Restore pages?" bubble opened as popups and took clicks.
- **Settings, history and bookmarks.** Settings opened from the menu; turning on the home button
  showed it in the toolbar. History listed the day's visits and those of the boot before. The
  bookmark manager first hung (below); in the second pass it listed the bookmark Ctrl+D had made.
- **Local storage.** In the first pass every page that touched `localStorage` hung, the bookmark
  manager among them. LevelDB in the storage service had asked the browser for its directory, to
  sync it; the browser's reply carried the directory's descriptor, which cannot pass between
  processes, so Mojo's channel to the service stopped writing and the service waited for replies
  that never came ([storage](#how-it-is-ported)). In the second pass `localStorage` and IndexedDB
  read and wrote.
- **Downloads.** In the first pass a download from a browser started in a Terminal, which sees
  everything, went to `/User/Home/Downloads`, and one from a browser opened from the launcher,
  which did not see that folder, stopped the browser in the file dialog Chromium falls back to. In
  the second pass, with the folder declared, a download from the launcher's browser went there,
  and Ctrl+S and Ctrl+O did nothing, as a dialog that is closed at once does.
- **Ending a renderer.** `ps` and `free` in a Terminal beside the browser, first pass:

  | Step | Chromium processes | Used memory |
  |---|---|---|
  | `example.com` in one tab | 7 | 524 MB |
  | `wikipedia.org` in a second tab | 9 | 632 MB |
  | the second tab closed | 6 | 501 MB |
  | `chrome://kill` in the first tab | 5 | 458 MB |
  | reloaded, then `chrome://crash` | 5 | 456 MB |

  `chrome://kill` and `chrome://crash` each showed the "Aw, Snap!" page, with error codes 15 and 11
  (the signal that ended the renderer), its process was gone from `ps`, and Reload loaded the page
  again in a new one. `sysctl memory.unattributed`, pageset pages no process pays for, stayed at
  73,728 throughout, so no shared buffer outlived the processes that held it.
- **Stopping the machine during writes.** A page wrote `localStorage`, IndexedDB and a history
  entry every 20 ms, from a browser started in a Terminal, and QEMU was quit three times while it
  did. Each time `mkdesktopfs.py --check` found the data volume sound and the browser started again
  and offered to restore its pages. The 16 SQLite databases of the profile, copied off the volume
  after the third stop with their journals, all passed `PRAGMA integrity_check`, History with
  2,231 visits. LevelDB opened every time. Where the origin's IndexedDB store had existed for
  minutes before the writes, 1,477 of about 1,500 records survived. Where the writes made the store,
  twice its directory held only LevelDB's `LOG` and `LOCK` after the stop, nothing else of the 45 to
  50 seconds of writes, and the browser made the store again empty; a fourth stop, of a new store
  on another origin, kept its files. Local storage kept 251 to 752 of 1,500 to 2,400 keys, Chromium
  itself writing them to LevelDB in batches. Why a new store's other names were lost is not known
  yet; the volume's checks find nothing wrong with what it holds.

On 2026-10-30 `www.apple.com` and `maps.google.com` were loaded on both architectures, from a
browser started in a Terminal, with no window, driven by DesktopOS's `tools/drive.py` at 1280x800:
on aarch64 under Hypervisor.framework, and on x86_64 under TCG. The production images were
DesktopOS `5fe16281`, with another piece of work's uncommitted changes to the key service in its
tree; the bundles were built against the SDK of that tree (recorded as `5fe16281e812-dirty`) with
the network-type and camera changes above. Both pages drew in full: Apple's page its banner, and
Maps its map, search box and location button. Maps showed no "No internet" banner, and the log had
no message from the quota manager or the video capture service. On x86_64 the log has "Slow
network is detected", Blink's notice that it shows fallback fonts while web fonts load, for
`apple.com`; on aarch64 it does not, so the network quality estimator is taken to have measured
TCG's slowness. A bundle built on 2026-10-27, before the storage fix above, drew only Apple's
navigation bar and kept loading after four minutes, with the storage service ending itself after 15
seconds with no connection.

Later on 2026-10-30, on aarch64 under Hypervisor.framework, driven the same way from the launcher
after the review sheet, in the production images of DesktopOS `ac19b661` with a bundle built
against its SDK: F11 hid the tab strip and toolbar with Chromium's "press and hold Esc" notice
and F11 brought them back, and a page's button calling `requestFullscreen()` gave the page the
whole window until Esc. Before, a page entering fullscreen ended the browser with "DCHECK failed:
fullscreen == IsFullscreen()" (an x86_64 laptop's log that day). The boot's log had no WebRTC
complaint about counting processors. x86_64's bundle was built and not run.

Later on 2026-10-30, on aarch64 under Hypervisor.framework, in the production images of DesktopOS
`41b00f15` with a bundle built against the SDK of `cfd94091`: over a `data:` page, a link showed
the hand, and elements styled `grab`, `grabbing`, `not-allowed`, `move`, `crosshair`, `progress`,
`help`, `zoom-in` and `zoom-out` showed the OS's cursors of those names. After the End key scrolled
another element under a still pointer, the cursor stayed the previous element's until the pointer
moved.

On 2026-11-02, on aarch64 under Hypervisor.framework, with QEMU's virtio sound device writing to
a WAV file on the Mac, in the production images of DesktopOS `665070277` with a bundle built
against its SDK (recorded as `665070277c38-dirty`): the review sheet listed "Play and record
sound", and the browser, opened from the launcher, played a `file:` page's sound after a click on
it. A Web Audio oscillator at 440 Hz played for its 4 seconds, then an `<audio>` element its 3
seconds of an 880 Hz WAV file, decoded by FFmpeg, and the element's `ended` event fired. The tab
showed its speaker while the sound played. In the WAV file each tone had the level the page gave
it times the OS's master volume (75%, −12.5 dB), with no gap: every 5 ms of both tones reached
the full level. The AudioContext's rate was 48 kHz. Latency and audio-video synchronization were
not measured. x86_64's bundle was built and not run.

On 2026-11-02 the desktop integration was tried on aarch64, under Hypervisor.framework with 4 GB
and no window, driven by DesktopOS's `tools/drive.py` at 1280x800, from the launcher: first in the
production images of DesktopOS `2b61bf0ce` with a bundle built against its SDK (recorded as
`e2457ec69e76-dirty`, the export of its tree before its commits), for the file input, Ctrl+O, the
clipboard and opening a download; then in those of `f30bb6780` (recorded as `9c8407bc4d1c-dirty`)
for the rest. The review sheet asked again, for "Open applications and files".

- **File dialogs.** A page's file input showed the OS's Open dialog over the browser, listing
  `/Home` though the browser saw only its downloads folder, and the page read the contents of the
  file chosen there. Ctrl+O opened `/Home/pick.html` chosen the same way, and Ctrl+S saved a page
  as `/Home/saved.html`, its 1,092 bytes of HTML written. "Save link as…" to `/Home` failed
  ([limitations](#limitations)).
- **The clipboard.** The address the omnibox copied with Super+C pasted into a Terminal with
  Super+V, and text copied in the Terminal pasted into the omnibox.
- **Opening.** Clicking a downloaded `hello.txt` in the download bubble opened it in vi in a
  Terminal beside the browser, and its Show in folder opened Files on `/Home/Downloads`. A
  `settings:system.display` link brought Chromium's prompt, "Open Settings?", whose button opened
  Settings on System / Display.
- **Crashes.** `chrome://inducebrowsercrashforrealz` brought the desktop's notice, "Chromium quit
  unexpectedly."; Details named the abort, two frames in libbase and one in Chromium by its
  offset, and the report, and Restart opened the browser again. Each crash of the browser left a
  report and a minidump in `/User/State/CrashReporter`. A renderer's `chrome://crash` showed
  "Aw, Snap!" with error code 11 within 3 seconds and nothing on the desktop, and the reporter
  logged it as it logged the others.
- **A crash in the OS.** In the first images the browser crashed three times, at startup, on
  Ctrl+J and on Ctrl+S, writing into a read-only page of libbase from the OS's statistics library, which two
  of its pool threads were in at once through `statvfs`. The crash reporter's log, every thread's
  frames, showed both; DesktopOS `18fc5c9cd` gives such calls turns, and with it the browser did
  not crash again.

x86_64's bundle was built and not run.

Later on 2026-11-02 submenus and fullscreen were tried on aarch64, the same way, at 1280x800 with
a scale of 2, in the production images of DesktopOS `047062135` with a bundle built against the
export of its tree before that commit (recorded as `bd4aca5d6215-dirty`).

- **Submenus.** In the browser's menu, against the screen's right edge, pointing at History opened
  its submenu on the menu's left, moved up to fit the screen, and pointing at a "3 tabs" item in it
  opened a third menu right of that item and level with it, since its left had no room. Escape
  closed only the third. Clicking New tab in the first menu while the second was open opened a tab
  and closed both. A page's `<select>` list still opened below it and took the arrow keys and Enter.
- **Fullscreen.** F11 covered the display, panel and frame included, and Super+Enter brought back
  the window and the browser's tab strip and toolbar; Super+Enter on the window put the browser in
  its own fullscreen. A page's button calling `document.body.requestFullscreen()` covered the
  display, after a reload too, and Esc or Super+Enter ended it. Before the browser's window host
  followed the compositor, Super+Enter left the page fullscreen inside the restored window. With
  the machine stopped while the browser was fullscreen, the next run's window opened fullscreen, as
  the compositor remembers for any application, and the browser in its own fullscreen.

x86_64's bundle was built, against the SDK of `047062135`, and not run.

On 2026-11-04 Viz ran in a GPU process of its own, on aarch64 under Hypervisor.framework with 4 GB
and no window, driven by DesktopOS's `tools/drive.py` at 1280x800 from the launcher, in the
production images of DesktopOS `98932ba99` with a bundle built against the SDK of `a124706ee`
(recorded as `a124706eeffa-dirty`). The new tab page, `chrome://gpu`, which reported canvas,
compositing and rasterization as software only, and `example.com` drew in the window, and the app
menu and the "Restore pages?" bubble in their popups; `ps` listed eight Chromium processes.
`chrome://gpucrash` ended the GPU process, which the crash reporter logged as a helper's crash, with
nothing on the desktop, and the browser started another: `example.com` then loaded and drew, and the
app menu opened and drew. x86_64's bundle was built, against the SDK of `98932ba99`, and not run.

Later on 2026-11-04 WebGL was built over ANGLE's Vulkan backend and tried on aarch64, the same
way, with a page that made WebGL 1 and WebGL 2 contexts, drew a triangle and read its pixels back,
logging to Chromium's log from a browser started in a Terminal:

- **Without a Vulkan device**, under QEMU's own virtio-gpu, in the production images of DesktopOS
  `36ca10fcb` with a bundle built against the SDK of its tree before the commit (recorded as
  `a175d34ce50e-dirty`), ANGLE found no device, three GPU processes in a row ended at startup, and
  the browser went on in software: the new tab page, `chrome://gpu` and `example.com` drew as before.
  In the run before, the review sheet asked for "Draw with the graphics processor", with its
  caution.
- **Under UTM 5.0.8 with MoltenVK** (`tools/drive.py --graphics vulkan`), with the same images and
  bundle, ANGLE made its display on Venus but offered OpenGL ES 2.0 at most, so the GPU process's ES
  3.0 context failed and it ended, twice, and the page got no WebGL context of either version.
- **With KosmicKrisp** as UTM's Vulkan driver in place of MoltenVK, through a wrapper around
  `tools/drive.py` that pointed the UTM runtime at it, in the production images of `98932ba99` with
  the bundle built before the Vulkan loader's rename, ANGLE offered ES 3.0. The GPU process started,
  and the page made both contexts, whose renderer was "ANGLE (Apple, Vulkan 1.4.343 (Virtio-GPU
  Venus (Apple M4) (0x00000064)), venus)". Each GPU process then ended on the context's first draw:
  the host's renderer refused a blob for memory ANGLE was mapping (`RESOURCE_CREATE_BLOB` failed in
  UTM's QEMU), and ANGLE stopped on an assertion in its buffer pool's error path. After two such
  ends the page's contexts were lost; the browser went on.

x86_64's bundle, built against the SDK of `36ca10fcb`, ran on the laptop (AMD Picasso, Radeon Vega
8 graphics, RADV RAVEN) on 2026-11-04, on a production system volume sealed `ddd72c6a7179`: the GPU
process started on RADV with nothing in the log about it, `chrome://gpu` reported
WebGL as "Hardware accelerated but at reduced performance", Chromium's words for WebGL drawn on the
GPU and read back for software compositing, and the spinning cubes of `get.webgl.org` and
`get.webgl.org/webgl2/` drew. This version's `chrome://gpu` has no line for WebGL 2.

Later on 2026-11-04, with opaque top-level windows composited on the GPU, x86_64's bundle ran on the
laptop again, on the same system volume. The first such bundle's GPU process used ANGLE's headless
display rather than its DesktopOS one, which Chromium's build had not chosen, and crashed reading a
window's channel as the headless display's window, three times, after which the browser drew in
software. With the DesktopOS display (Ports `5a92b3f`), `chrome://gpu` reported compositing and
WebGL as hardware accelerated, and rasterization as software only: Chromium rasterizes on the GPU
by default only on Windows, macOS, ChromeOS and Android, and elsewhere through a field trial,
which DesktopOS's builds now stand in for by turning it on. With it on (Ports `19d4041`),
`chrome://gpu` reported rasterization as hardware accelerated too. In that run the browser once
stopped on a debug check, `policy_applier_` being null after the compositor refused a cursor
message, which has not happened again.

Later on 2026-11-04 popups that keep their compositor windows were tried on aarch64 under
Hypervisor.framework with no window, driven by `tools/drive.py` at 1280x960 with a scale of 2, in
the production images of DesktopOS `7776cf507` with a bundle built against its SDK. With no Vulkan
device there, every window was composited in software, so this tried the popups' lifecycle and not
their GPU surfaces. The "Restore pages?" and Memory Saver bubbles drew in their popups, and the app
menu with its "Bookmarks and lists" submenu beside it. The omnibox's suggestions opened, narrowed
as more was typed, hid on Escape and showed again, placed as before, on the next key. A page's
`<select>` list opened, took the arrow keys and Enter, and opened again with the new choice. One
tooltip moved from the reload button to the back button with new text and a new size.

x86_64's bundle from the same tree (Ports `1489093`) then ran on the laptop, with popups composited
on the GPU. Menus opened and drew, but the space around the app menu's rounded
corners was blue. Views makes a window's compositor clear to transparent only when its platform
window says its contents should be, which DesktopOS's did not, so a translucent menu cleared to
the frame's color, and Viz on the GPU, with debug checks on, first cleared its root pass to blue to
show what it had not drawn. With the platform window saying so (Ports `0054` in
[patches/src](../chromium/patches/src)), the app menu over a black page on aarch64, in software,
showed black around its corners; the x86_64 build with it has not run on the laptop.

Later on 2026-11-04 a browser window hidden in a stack was tried on aarch64, the same way, in the
production images of DesktopOS `bf679fc4d` with a bundle built against the export of its tree
before that commit (recorded as `7776cf507b28-dirty`).
A page put its visibility and a count of its animation frames in its title. A Terminal opened from
the launcher became a tab of the browser's stack and hid it: the browser's tab label read
"hidden 139", and five seconds later still did. Showing the browser's tab again with
Super+Page Up made it "visible" and counting again.

The logs have Chromium's notes about what DesktopOS's Ozone platform and base do not implement
(the screen saver and idle time, modal windows, the battery, resident page counts), a missing
`liboptimization_guide_internal.so` that Chromium only loads if it is there, and a repeated
"Requested load of chrome://newtab/ for incorrect profile type". Before DesktopOS `b1d30dda`, the
C library also logged a missing `if_nametoindex` for each of the network process's interface
addresses, as a `FATL` line, though the call only failed; and before `ac19b661`, Chromium's own
stack trace for a crash stopped at the C library's signal trampoline.

On 2026-11-05, `./ports.py build --all --arch all` built it for both architectures against SDKs
exported from OS commit `7f48d7bd7` (recorded as `a8593a1af4d5-dirty`, the export of its tree before
the commits), whose toolchain is LLVM 23.1.5 and Rust 1.99.1. It was not run against them.

On 2026-11-06 the key for saved passwords and cookies
([how it is ported](#how-it-is-ported)) was tried on aarch64 under Hypervisor.framework with no
window, driven by `tools/drive.py` at 1280x800, in the production images of DesktopOS `b9399afbc`
with a bundle built against its SDK, on the data volume the build had made. Opened from the
launcher, after its review sheet, which does not list the secret, the browser had the key agent make
its secret at its first start. A page served from the Mac at `10.0.2.2` set a cookie lasting a day,
which the browser sent back when the page was reloaded. Closed from its caption and opened again from
the launcher, the browser sent the cookie with its first request to the page, and the agent made no
second secret. Read from the stopped machine's data volume, the profile's three cookies, two of
Google's from the new tab page and the page's, were all under `v11` with no plain value, and
`keys secrets` in a Terminal listed `/User/Apps/Chromium/Chromium` and `safe-storage`. x86_64's
bundle from the same tree built and was not run. A profile holding data under `v10` from before,
and a browser run from outside `/User/Apps`, were not tried.

On 2026-11-07 Chromium 156.0.8078.88 was tried on aarch64 under Hypervisor.framework with no
window, driven by `tools/drive.py` at 1280x800, in the production images of DesktopOS `f66ead360`
with a bundle built against its SDK (recorded as `7efbf3d6acf0-dirty`, the export of its tree
before the commits), on the data volume of earlier runs. Opened from the launcher, it showed its
icon in the caption and the new tab page, `chrome://version` read 156.0.8078.88 and V8 15.6.75.36,
and `example.com` loaded. That day `./ports.py test --all --arch all` built it for both
architectures against the same SDKs; x86_64's bundle was not run.

Later on 2026-11-07, with the patented codecs built, the same way in the production images of
DesktopOS `e6534881e` with a bundle built against the SDK of `9cf70d8b1` (recorded as
`9cf70d8b1b77-dirty`), a `file:` page in `/Home` opened from a Terminal reported `canPlayType`
"probably" for H.264 and AAC in MP4 and VP9 in WebM, and `MediaSource.isTypeSupported` true for
the three; HEVC was neither. It played Chromium's own `bear-1280x720.mp4` (H.264 and AAC), muted,
to its end: 82 frames at 1280x720 shown and none dropped, and 25,053 bytes of audio decoded.
x86_64's bundle from the same tree built and was not run.

On 2026-11-08, with VA-API decoding built (`0057`, `0058`), on aarch64 under Hypervisor.framework
driven by DesktopOS's `tools/drive.py` at 1280x800, in the production images of DesktopOS
`b15e63cb7` with a bundle built against its SDK (recorded as `4446ed5ab66d-dirty`): opened from a
Terminal on `file:///Home/bear.mp4`, the browser started and played the clip to its end in
software, where there is no VA-API driver, with no warning from the Loader but the one about
`liboptimization_guide_internal.so` it always gives. Decoding on the GPU needs the laptop.

On the laptop on 2026-11-08, x86_64's bundle from the same tree, on production builds of DesktopOS
from `b15e63cb7` on, opened from a Terminal on clips copied to `/Home/vaapi`. `chrome://media-internals`
named `VaapiVideoDecoder` for `bear-1280x720.mp4` (H.264 and AAC), which looked right, and for
`buck-1280x720-vp9.webm`, `bear-vp9.webm` and `bear-320x240-vp9_profile2.webm`; the two below 360
lines need `--disable-features=ResolutionBasedDecoderPriority`, without which Chromium chooses
software for them. `bear-1280x720-hevc.mp4` played to its end on `VaapiVideoDecoder`, in its third
launch: all 82 frames decoded, and video and sound both reached their ends, by the
`media/filters` and `media/renderers` logs (`--vmodule=video_renderer_impl=3,renderer_impl=3,audio_renderer_impl=2,mojo_video_decoder=3`).
So did a copy of the H.264 clip with the HEVC clip's layout, video first with edit lists. In the
two launches before that, 8-bit HEVC and 10-bit HEVC stayed on their first frame. The one captured,
8-bit, ran after a 312-second suspend, and its decoder went idle after 14 buffers and 12 frames with
no VA error, past the 10 buffers and 7 frames at which the clock started in the launch that played.
On DesktopOS `bd2792324`, after a 36-second suspend, 8-bit HEVC, 10-bit HEVC and the H.264 clip each
decoded all 82 frames and played to the end with sound, so a suspend with nothing playing does not
bring the freeze on. A suspend during playback did, until DesktopOS `e18a1d9e7`: the HDA driver lost
submissions made while it slept, after which no stream's audio moved or could start, and a video
follows its audio clock. Whether a stream was playing at that 312-second suspend was not recorded.
Chromium does not play MPEG-2 in a transport stream, and downloads it.

On 2026-11-08, with `0059`, on aarch64 under Hypervisor.framework driven by DesktopOS's
`tools/drive.py` at 1280x800 with `system.display` scale 1.25, in the production images of DesktopOS
`bd2792324` with a bundle built against its SDK (recorded as `ec76d12bc4b6-dirty`), run with
`--disable-gpu`: a page using Hacker News's font rules, whose `sans-serif` resolves to Arimo, measured
fractional glyph advances in device pixels (`i` at 7pt 2.594, where the same build without the patch
gave 3.000), and its small text was evenly spaced. x86_64's bundle from the same tree, against
`a711668e184d`, built and was not run.

On 2026-11-09, on aarch64 under Hypervisor.framework driven by DesktopOS's `tools/drive.py` at
1280x800, in production images built from a DesktopOS working tree at `459bdabc0` with uncommitted
edits, with a bundle built against the SDK recorded as `4affb159f956-dirty`: opened from the launcher,
the browser reached the New Tab page and stayed up for the 40 seconds watched, with the window titled.
x86_64's bundle from the same tree built and was not run. A bundle built before `4affb159f` aborts
on a DesktopOS with that commit, seconds after launch, in `Check failed: widget_destroying_handled_`
(x86_64's on the laptop, 2026-11-09).

The browser's User-Agent names the platform `X11; DesktopOS x86_64` on both architectures,
`navigator.platform` is `DesktopOS` and the `Sec-CH-UA-Platform` client hint is `"DesktopOS"`. On
2026-11-09, on aarch64 under Hypervisor.framework at 1280x800, in production images built from a
DesktopOS working tree at `d7305c7e2` with uncommitted edits, with a bundle built against the SDK recorded as
`4affb159f956-dirty`: one Google search (`python programming language`) got the full results page,
with AI Overview, site icons and the Sign in button, and the User-Agent and `navigator.platform` read
back from a page as above. With a platform of a bare `(DesktopOS)`, the same search in the same
session got a simplified page of plain results without site icons. Other sites have not been compared.
x86_64's bundle built and was not run.

Later on 2026-11-09, with `0061` and `0062`, on aarch64 under Hypervisor.framework driven by
DesktopOS's `tools/drive.py` at 2000x1600 with a scale of 2, in production images built from a
DesktopOS working tree at `791830594` with uncommitted edits, with a bundle built against the SDK
recorded as `4affb159f956-dirty`, opened from the launcher. In the browser's menu, a click on "Open
bookmarks manager" in the "Bookmarks and lists" submenu opened `chrome://bookmarks`, a click on
"Name window…" in "More tools" showed its dialog, and a click on "Import bookmarks and settings…"
opened `chrome://settings/importData` with the import dialog over it, offering a bookmarks HTML
file; its Choose File button opened the OS's file dialog, which was cancelled, so importing a file
has not been tried. Settings' Autofill page loaded, and the log had no error from a page's script.
Before `0061`, a click on an item of any submenu closed the menus and did nothing else; before
`0062`, the import dialog did not open and the log had errors from the bookmark manager's and
Settings' scripts. x86_64's bundle built and was not run.

## How it is ported

The patches are the chromium port's: those in [patches/src](../chromium/patches/src) from
`0016` on, and those in ANGLE, BoringSSL, Dawn, FFmpeg, libaom, libjpeg-turbo, libvpx, OpenH264
and WebRTC, are for the content layer and the browser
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
  buttons or frame edge of its own, and has no system menu. Fullscreen is the compositor's
  ([fullscreen](../../DesktopOS/services/windows.md#layout-and-decorations)): Chromium's request
  changes the platform window's state at once, as Views expects, and asks the compositor, whose
  answer and then configuration decide from there. The browser's window host follows a change the
  compositor makes, as Linux's follows a window manager's, so Super+Enter takes a fullscreen page
  out of fullscreen with the window, and a window the compositor opens fullscreen, as it does where
  the browser's last window closed fullscreen, is in the browser's fullscreen. A window the
  compositor takes off screen, as a tab of a stack behind another or in a hidden workspace
  ([input](../../DesktopOS/services/windows.md#input)), reports itself occluded until it is shown,
  so its pages are hidden as a background tab's are and stop drawing; Aura applies a window's
  hidden state to its pages only on ChromeOS.
- **Popups.** A menu, a `<select>` list, a bubble or a tooltip is an anchored popup of the window
  that owns it: the tiled window, or for a submenu, or a menu or tooltip of a bubble, the popup it
  belongs to ([anchored popups](../../DesktopOS/services/windows.md#anchored-popups)). It is open
  while Chromium shows it, at its bounds relative to the top-level window, below the rectangle it
  was opened from when Chromium gives one, or for a submenu beside its item on the side Chromium
  asks for; the compositor may move it to fit, or flip a submenu to the other side. Its compositor
  window opens the first time Chromium shows it, and after that is hidden, shown again and moved
  with new bounds without closing, so what draws it lasts as long as the platform window. Shown
  again, it is placed again first, since its owner may have moved meanwhile, and a popup the
  compositor will not show again, as for an owner that has lost the focus, is dismissed, as one it
  will not open is. A window the compositor never shows, such as a drag image or a popup of a
  window that cannot own one, opens none. A menu's or a `<select>` list's keys
  go up its chain of owners to the first window that keeps its own, where Chromium looks for them,
  and the top-level window stays active while one of its popups has the focus. A press on the
  top-level window that dismisses its popups is dropped with its release; a press on a menu with
  its submenu open reaches the menu, which closes the submenu itself. A menu's first window holds
  Chromium's capture for the whole menu, so a popup's motion, buttons and scrolling go to the popup
  of its chain that has capture, as a pointer grab sends them on other platforms. A window Chromium
  asks to be translucent, such as a menu with rounded corners, is.
- **Extension features.** Chromium's own pages reach the browser through private extension APIs,
  several of which are limited to a list of platforms. DesktopOS counts as Linux for those lists.
- **Drawing** is by Viz in the GPU process. The browser process opens every compositor window and
  gives the GPU process a channel of its own to each (`Window.connect`,
  [buffers drawn on a GPU](../../DesktopOS/services/windows.md#buffers-drawn-on-a-gpu)), wrapped in
  a handle descriptor for Mojo, through an interface the Ozone platform adds to the GPU process,
  which takes them on a thread of its own. A GPU process started again after a crash is given a new
  channel to every open window, and a popup opened again gives one for its new compositor window.
  Viz composites a window on the GPU where it can, top-level windows, menus, bubbles and other
  popups alike: the GPU process asks for another channel to the window, waiting for the browser's
  if it has not come yet, and ANGLE's DesktopOS window surface presents on it, through Mesa's
  `VK_DESKTOP_window_surface` ([windows](../../DesktopOS/ports/mesa/README.md#windows)), which
  the OS offers where the compositor composes on the AMD GPU. An opaque window draws with an EGL
  config without alpha, and a translucent one, such as a menu with rounded corners, with one that
  has alpha, which ANGLE presents premultiplied for the compositor to blend. The browser tells the
  GPU process when a window closes, so a GPU surface still waiting for its channel stops waiting
  and draws nowhere: Viz takes a surface that cannot be made to mean the GPU cannot composite.
  Tooltips Viz composites in software, as on every platform, and so a window the compositor never
  shows. So does every window where a window cannot have a GPU surface, as where no Vulkan driver
  offers window surfaces: Viz then turns GPU compositing off. A window composited in software is
  drawn through the platform's
  canvas, which keeps Viz's frame in a bitmap and copies what changed into a buffer it acquires on
  the channel the browser gave, redrawing what a reused buffer lacks from its age and a history of
  damage. One frame is in flight at a time, acknowledged once the compositor has it. A frame for a
  window no channel reaches yet, or whose channel has ended, waits for the next one.
- **The GPU.** GL is ANGLE, linked into Chromium, on its Vulkan backend over the system's Vulkan
  loader and driver (the [Mesa port](../../DesktopOS/ports/mesa/README.md): RADV on the laptop's
  AMD GPU, Venus under UTM), through ANGLE's DesktopOS display; the manifest declares
  `devices:gpu`, which the review sheet asks for with its caution. The GPU process asks for OpenGL
  ES 3.0. Where it cannot have it, as with no Vulkan device or one on which ANGLE offers only ES 2,
  it ends at startup and Chromium carries on as it would with `--disable-gpu`: WebGL is unavailable
  and everything draws in software. Where it can, WebGL draws on the GPU, and so does Chromium's
  compositing and rasterization of the windows Viz composites on the GPU; a WebGL canvas in a window
  composited in software has its frames read back. ANGLE's system information lists the Vulkan
  driver's devices, as on Fuchsia. WebGPU is not built.
- **Video decoding on the GPU** is Chromium's VA-API decoder, built as for Linux (`0058` in
  [patches/src](../chromium/patches/src)), where the OS has a VA-API driver for the GPU: radeonsi
  on the laptop's AMD GPU ([video](../../DesktopOS/drivers/video.md)). The GPU process opens
  the OS's display, libva-desktop's `vaGetDisplayDesktop()`, when a decoder or its list of
  profiles is first needed, and closes it when the last decoder ends. As on Linux, the driver
  allocates each frame and exports it, here as libgpu descriptors, and the Ozone platform imports
  those into ANGLE as dma-bufs (`EGL_EXT_image_dma_buf_import`, `0057`), as one NV12 or P010 image
  that RADV samples through a YCbCr conversion, with the frame's own matrix: BT.709 too, which
  upstream passes as BT.601 to match ChromeOS's display overlays. ANGLE imports P010 through
  [its](../chromium/patches/src/third_party/angle) `0004`. Nothing makes the compositor's reads of a frame wait for its decode, as the fences on a
  dma-buf do on Linux, so the decoder waits for each frame (`vaSyncSurface`) before it goes out.
  Where the display cannot be made, as under QEMU and UTM and on aarch64, which has no VA-API
  driver, FFmpeg decodes in software. Encoding through VA-API is off by default, behind
  `AcceleratedVideoEncoder`, as on Linux.
- **Input.** Keys arrive by name and become DomCodes, with the modifiers tracked and the text from
  the key's character, through Ozone's minimal input method. Super+C, X and V, which the compositor
  sends as editing requests rather than keys, arrive as Control with the key, which is what
  Chromium copies, cuts and pastes on, as Control with the key itself does. Pointer buttons, motion
  and wheel steps become Chromium's events. A window holds pointer capture until it releases it,
  another window takes it, or it stops being active. Cursors are those of the OS's Cursors icon set
  nearest to Chromium's, or pictures for custom ones; copy, alias, context menu and the
  drag-and-drop cursors other than refusal have nothing near them and show the arrow.
- **The clipboard** is the compositor's, which every program shares
  ([clipboard](../../DesktopOS/services/windows.md#clipboard)), reached through any of the browser's
  windows. The compositor holds at most 32 KiB in at most 8 formats, so a copy goes to it in the
  formats that fit, plain text first, then HTML and a URI list, then the rest smallest first, with a
  token of that copy's own; the X11 names Chromium gives plain text besides `text/plain` are left
  out. Chromium keeps the whole copy, and while the compositor still holds the token it pastes its
  own, formats that did not fit included, such as a copied image; other programs see what fit, or
  nothing when even the text did not. The compositor says nothing when another program writes, so
  each time a browser window takes the focus, the clipboard's formats and text are compared with
  what they were, and Chromium hears of a change if they differ. There is no selection clipboard.
- **File dialogs** are the OS's own, which its Open service draws in a dialog of the browser's
  window, the powerbox ([dialogs](../../DesktopOS/library/ui/files.md#dialogs)), asked for through a
  `DesktopOSExtension` of the window's platform window. The file the person chooses is added to what
  the browser sees before Chromium hears its path. The dialog opens or saves one file: a choice of
  several files is one, and a choice of a folder is canceled at once, as for a folder upload or the
  downloads folder in settings. It does not say which kind of file was chosen, so Chromium hears the
  one it asked to start with, which is how a page is saved, HTML only or complete. Of the browser's
  processes, the browser sees the file; it opens the file for its children, as for an upload.
- **Opening files and links in other programs** goes through the OS's
  [Open service](../../DesktopOS/services/open.md), which the manifest declares (`open`): a download
  opened, or one of its type opened when done, with the application chosen for its type; the folder
  of a download whose folder is shown, which Files opens, without the download selected; and a link
  whose scheme the browser does not show, with the application chosen for the scheme (`Open.url`),
  once the person agrees in Chromium's prompt, which names that application (`Open.urlHandlers`).
  Chromium shows no prompt, and opens nothing, for a scheme nothing installed opens. A file or
  folder is given to the program to write where the browser may write it, and to read otherwise.
  When nothing installed opens a file, the browser logs so and shows nothing.
- **Crash reports** are the OS's [crash reporter](../../DesktopOS/services/crashreporter.md)'s.
  Chromium installs no handler of its own that prints a stack trace and raises the signal again, so
  the reporter captures each crashed process as it faulted: it logs every thread's frames, and writes
  a text report and a minidump to `/User/State/CrashReporter`. The browser's crash brings the
  desktop's notice, with Restart; a renderer's or another child's is a helper's
  ([helpers](../../DesktopOS/services/crashreporter.md#helpers)), which the reporter records without
  a notice, and the browser shows its own page for it, such as "Aw, Snap!". Frames in Chromium are
  named only within an exported function and given as `Chromium+0x` and an offset otherwise, which
  `llvm-symbolizer` resolves against the unstripped `out/chrome-<arch>/chrome` of the build that
  ran. Crashpad is not built, so `chrome://crashes` lists nothing.
- **Processes.** There is no fork, so no zygote: each child is the program launched afresh with
  `posix_spawn`, the Mojo endpoint and shared files mapped to Chromium's global descriptors. The
  program's path is the one the Loader started the browser from, not resolved through links, so a
  child of the installed bundle is `/User/Apps/Chromium/Chromium` as the browser is, and the OS takes
  it for the same application.
- **Fonts** come from the OS's own font manager ([its Skia port](../../DesktopOS/ports/skia/README.md#text)),
  compiled against Chromium's Skia from the SDK's `share/skia/fonts.cpp`: the person's fonts in
  `/User/Fonts`, then the system's in `/Desktop/Fonts`. Its aliases give Times New Roman, Arial
  and Courier New, Chromium's defaults for the generic families, to Tinos, Arimo and Cousine, and
  its fallback follows the page's language, so Han characters take the forms of the language the
  page declares. Its typefaces are FreeType's rather than Fontations', so Chromium's FreeType keeps
  COLR color layers for the system's COLRv1 emoji. Blink and gfx take fonts through Skia alone, as
  on Fuchsia. Pages are drawn with `gfx`'s Skia defaults, which `0059` hands to the renderers:
  slight hinting, which FreeType's autohinter applies vertically only, with subpixel positioning
  and linear advances, at every display scale.
- **Networking.** Names are resolved by the system through `getaddrinfo`, certificates are checked
  against the Chrome Root Store alone, and network changes are not followed: the connection's type
  is always unknown, which Chromium and pages take as online.
- **Sound.** Chromium's audio manager plays each of its output streams through the OS's
  [audio service](../../DesktopOS/services/audio.md), on a connection and a thread of its own,
  as signed 16-bit samples at the stream's own rate, one or two channels, which the service mixes
  with other programs' sound and converts to the device's rate. The service's finishing reading a
  submitted buffer is what asks the page for more, so its mixer paces the stream. Chromium mixes
  more channels down to two first. Its buffers are 10 ms by default and at most 1,024 frames; the
  stream gathers small ones into each submission, so that two of the service's periods stay
  queued. Chromium's volume is the stream's gain; the OS's master volume applies on top. The
  delay reported to the page is what is queued with the service plus four of the device's
  periods, the most the service keeps queued, an estimate rather than a measurement. A stream that
  cannot open, as on a machine with no sound device, plays to nothing instead. The browser
  process holds the streams, since Chromium's audio service runs inside it as on Fuchsia, and the
  manifest declares `audio`. There is one output, the service's, and no input: capture is
  silence.
- **Codecs.** The patented ones are built, as in Google's Chrome (`proprietary_codecs` and FFmpeg's
  `Chrome` configuration in [port.py](port.py)): MP4 and HLS, H.264 and AAC, which FFmpeg decodes
  in software, and H.264 encoding for WebRTC through OpenH264, built without the assembly
  Chromium gives it only on x86 Windows, macOS, Linux and ChromeOS, and counting processors as on
  Fuchsia (its one patch). HEVC plays in Chromium only through a platform's decoder: it is
  offered where VA-API decodes it ([video decoding](#how-it-is-ported)), and not elsewhere.
- **Cameras.** There are none: the video capture service lists no devices and opens none, since
  DesktopOS has no camera driver.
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
  names in the home directory, Linux's choices when XDG names none. Of those, the manifest declares
  only the downloads folder, `/Home/Downloads`, which the browser makes if it is not there, so
  opened from the launcher it sees no other folder of the home directory.
- **Storage.** The storage service, which keeps local storage, session storage and the other
  per-site stores, runs in a process of its own, as on Linux, and reaches the profile through the
  browser's filesystem interface. LevelDB there syncs no directory: `fsync()` of a directory does
  nothing on DesktopOS, and the browser would have to send the service the directory's descriptor,
  which cannot pass between processes.
- **Saved passwords and cookies** are encrypted with a key DesktopOS's key agent keeps for the
  browser: a [secret](../../DesktopOS/services/keys.md#secrets) the agent makes the first time the
  browser asks for it, by the name `safe-storage`, and gives to it alone, which the manifest declares
  (`keys:secret/safe-storage`). Chromium encrypts with it as AES-256-GCM, under the tag `v11`
  (`DesktopOSKeyProvider`, `0056` in [patches/src](../chromium/patches/src)). The fixed key of
  Chromium's POSIX key provider, which Linux falls back to without a key store, stays to read what
  was encrypted with it, under `v10`; what is written from then on uses the agent's key, and nothing
  re-encrypts what was there. The agent keeps secrets only for installed applications, so a browser
  run from outside `/User/Apps` is given none: it encrypts new data with the fixed key, and what the
  agent's key encrypted is temporarily unavailable to it rather than dropped. The key keeps a
  profile's passwords and cookies from a program that can read its files but cannot ask the agent as
  the browser; the agent's store is not encrypted, so it does not keep them from one that can read
  the store.
- **Notifications** are shown by the browser's own message center: DesktopOS has no notification
  service for a program to post to.
- **The process singleton** is Linux's, a local socket in `/tmp` and links in the profile, without
  its check that the socket's directory is the user's alone: DesktopOS has no owners or permission
  bits ([the C library](../../DesktopOS/library/README.md)).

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
- **The GPU.** Tooltips are composited in software ([drawing](#how-it-is-ported)). Compositing
  top-level windows and popups and rasterizing on the GPU have run on the laptop; translucent
  windows clear around their content there has not been seen.
  WebGPU is not built. The GPU needs a Vulkan device on
  which ANGLE offers OpenGL ES 3.0: none under QEMU's own virtio-gpu, and under UTM none with the
  MoltenVK driver it uses ([GPU](#how-it-is-ported)). WebGL runs on the laptop's RADV.
- **Fonts.** No installed family stands in for Chromium's `cursive` and `fantasy` defaults,
  Script and Impact. Chinese, Japanese and Korean have a regular weight only, so their bold is
  Skia's emboldened outline.
- **Desktop integration.** No drag and drop, and no dead keys or input methods.
- **The clipboard** shares at most 32 KiB, in at most 8 formats, with other programs: a larger copy,
  such as most images, pastes only within the browser ([clipboard](#how-it-is-ported)). Chromium
  hears that another program changed it only when a browser window next takes the focus.
- **File dialogs** choose one file and no folder: a page's folder upload and the settings page's
  downloads folder are canceled at once. The browser is given only the file chosen, so what writes
  beside it fails: a link saved outside the downloads folder ("Save link as…"), which Chromium
  writes as a `.crdownload` file beside it first, fails as "Insufficient permissions". A page saved
  complete there writes its HTML; its folder of resources beside it was not tried and is expected
  to fail the same way. Tokens the Open service gives for a chosen file are not kept, so the file
  is the browser's only until it ends: the next run's downloads list shows a page saved that way as
  "Deleted", and a page's file handle does not last to the next run.
- **Popups.** A window has one menu, list or bubble open at a time, and one tooltip besides, so a
  second bubble of the browser window closes the first. Chromium places menus within the window,
  which it takes for the screen, and the compositor holds them within the screen, so a menu taller
  than the window is cut off at the window's bottom with a scroll arrow. Menus have no outline, so a
  white menu over a white page shows only its items. A popup shown again shows what it last drew
  until it draws again, which can be its old contents for a frame.
- **Video decoding on the GPU** has frozen on the first frame of HEVC clips in some launches, for
  reasons not yet found ([results](#results)). Each frame is waited for on the
  processor before it goes out, which holds the decoder's thread while the engine decodes. A frame
  made elsewhere cannot be given to the decoder or its image processor: Chromium sizes a dma-buf
  with `lseek`, which a libgpu descriptor refuses. So VA-API cannot convert a format the compositor
  cannot import; the frames it decodes into, NV12 and P010, both import.
- **Sound** has one output, the OS's, and no input: capture is silence, since DesktopOS records
  no sound. The delay the browser reports for synchronizing sound with video is an estimate
  ([sound](#how-it-is-ported)). Flushing a stream cannot take back what is already queued with
  the audio service, which plays out.
- **Opening files and links.** Showing a download in its folder opens the folder without selecting
  it, and only for a folder the browser sees: the downloads folder, not the folder of a file saved
  elsewhere, which fails with a line in the log. A link whose scheme nothing installed opens does
  nothing, with no message.
- **Crash reports.** Chromium's frames are named on the machine only within its exported functions
  ([crash reports](#how-it-is-ported)), and `chrome://crashes` lists none of the OS's reports.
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
- **Stores made just before a stop.** Twice of three times, an IndexedDB store the browser made 45
  to 50 seconds before the machine was stopped by cutting its power came back empty, its LevelDB
  files gone but for `LOG` and `LOCK` ([results](#results)). The cause, in the browser's writes or
  the OS's file system, is not known.
- **Google services.** The build has no Google API keys, so sync, translation, safe browsing's
  lookups and the other services that need them are off, and an infobar says so.

## Next steps

The browser's next steps are the Chromium port's ([next steps](../chromium/README.md#next-steps)):
what trying its fundamentals left open, desktop integration, confined processes, and the GPU.
