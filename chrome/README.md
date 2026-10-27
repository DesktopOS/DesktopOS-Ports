# chrome

This port builds Chromium's browser, `//chrome:chrome`, as the `Chromium` bundle: tabs, the
omnibox, history, bookmarks, downloads, profiles and settings, over the content layer that the
[content_shell port](../content_shell/README.md) brought up. It is the fifth milestone of the
[Chromium port](../chromium/README.md), built from that port's checkout, where its patches are
(`CHECKOUT` in [port.py](port.py)), with the optional features off. It has been built and run only
on aarch64, where it opens a browser window and loads pages ([results](#results)).

## Building and installing

```sh
./ports.py build chrome --arch aarch64
```

GN loads only `//chrome:chrome` and what it depends on (`labels` in [port.py](port.py)). The build
is in `build/gclient/chromium/src/out/chrome-aarch64`, and it stages `out/aarch64/Chromium`:

```
Chromium/Chromium                        the program, stripped (359 MB)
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

With the machine stopped, `./ports.py install chrome --arch aarch64` puts the bundle in the
production build's data volume as `/User/Apps/Chromium`. The launcher lists it as Chromium, and
the first time it is opened the OS asks, on its review sheet, whether to allow what the manifest
declares. From a Terminal it is `/User/Apps/Chromium/Chromium`, which takes Chromium's switches. The
browser keeps its profiles in `/User/State/Chromium`.

## Results

Built against the aarch64 SDK of DesktopOS `ea509f64` (staging recorded `ea509f640e75-dirty`) on
2026-10-27, and run in the production images of DesktopOS `f1f9248f` under Hypervisor.framework
on the Apple silicon Mac, with 4 GB and 4 processors and no window, driven through QMP:

- Opening Chromium from the launcher showed the OS's review sheet with the five things the
  manifest declares, and Open started the browser.
- The browser opened a window of the compositor, captioned with the page's title and Chromium's
  icon, with the tab strip, the toolbar and the omnibox below it and no caption buttons of its
  own. The new tab page drew, with an infobar saying Google API keys are missing.
- Typing `example.com` in the omnibox loaded the page from the internet, with its Arabic,
  Chinese and Cyrillic text shaped and drawn.
- The profile in `/User/State/Chromium` lasted from one boot to the next: after a machine was
  stopped by quitting QEMU, the next start offered to restore its pages.

Clicking, menus, more than one tab, settings, downloads, sign-in and file dialogs were not tried.
The log has Chromium's notes about what DesktopOS's Ozone platform and base do not implement (the
screen saver and idle time, modal windows, the battery, resident page counts), a missing
`liboptimization_guide_internal.so` that Chromium only loads if it is there, and WebRTC's
complaint that it cannot count processors.

## How it is ported

The patches are the chromium port's ([patches/src](../chromium/patches/src)). The browser runs on
the content_shell port's Ozone platform, Viz and process model
([how content_shell is ported](../content_shell/README.md#how-it-is-ported)). `//chrome` chooses
desktop behavior through lists of platforms that name Windows, macOS and Linux; DesktopOS joins
those lists where it shares the behavior, such as the browser window, the tab strip, profiles,
sign-in and the settings pages, and has its own files where Linux's integrate with the desktop
through XDG, D-Bus or GTK:

- **The window.** A browser window is an ordinary window of the Ozone platform, in a frame the
  compositor draws with the title, the icon and the buttons. The browser draws the tab strip and
  toolbar inside it, with no caption buttons or frame edge of its own, and has no system menu.
- **Drawing.** Viz runs in the browser process and draws in software: the browser turns on
  `--in-process-gpu` and `--disable-gpu` for itself, as content_shell does.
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

These are limitations of the build; none has been checked in a running browser.

- Everything [content_shell lacks](../content_shell/README.md#limitations): a sandbox, a GPU,
  desktop integration, audio and crash reports.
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

1. Build for x86_64 and run it there.
2. Try the fundamentals by hand: tabs, menus and bubbles, settings, history, bookmarks and a
   download.
3. Supply the services the browser now goes without: file dialogs and opening files and links
   over the OS's Open service, a key store for saved passwords and cookies, the clipboard, a
   status icon in the shell's bar, and crash reports.
4. Confine the renderers ([the plan](../chromium/README.md#proposed-milestones)).
