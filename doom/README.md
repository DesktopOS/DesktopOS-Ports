# Doom

This port builds [DoomGeneric](../external/doomgeneric) as the `Doom` bundle for
aarch64 and x86_64. It uses native windows, keyboard and mouse events, monotonic timing and
libc file operations, and PCM sound effects through the Audio service. The engine renders in software at 320×200; Skia scales its
image to a centered 4:3 rectangle with nearest-neighbor sampling and black bars.

## Building and installing

```sh
./ports.py build doom --arch all
```

stages `out/<arch>/Doom/Doom`. Copying the `Doom` directory into `/User/Apps` installs
it. For a QEMU run, with the machine stopped, this installs it and a WAD in the
production build's data volume:

```sh
./ports.py install doom --entry /Home/Doom/doom1.wad doom1.wad
```

The [build](meson.build) compiles upstream's `SRC_DOOM` list, less the X11 frontend,
with upstream's warnings off, and links it with the adapter in [src](src). The
[patches](patches) change upstream for normal exit, console and Logger errors, writable
configuration and save paths, IWAD discovery, native mouse polling and capture, and
sound module selection without SDL. The multiplayer backend is not enabled. Upstream
carries its [GNU GPL license](../external/doomgeneric/LICENSE); game data is separate.

## Game data and launch

Supply a Doom IWAD separately. No game data is bundled or downloaded by the build.
Put a conventionally named WAD, such as `doom1.wad`, `doom.wad` or `doom2.wad`, in
`/Home/Doom`, then launch `Doom` from the desktop bar. Names are case-insensitive
when identifying the game, but filesystem lookup uses the actual filename.

zsh does not search bundles, so from Console the program is named by path:

```sh
/User/Apps/Doom/Doom -iwad /Home/Doom/doom1.wad
/User/Apps/Doom/Doom -iwad /Home/Doom/doom2.wad -warp 1
```

Automatic discovery searches the current directory, `DOOMWADDIR` if set, then
`$HOME/Doom`. An absent or empty `HOME` uses `/Home`. `DOOMWADPATH` is not parsed.
The engine's IWAD preference determines which game starts when several are found;
use `-iwad` to select one. See [the upstream search implementation](../external/doomgeneric/doomgeneric/d_iwad.c)
and [the patch](patches/0003-Search-the-working-directory-DOOMWADDIR-and-HOME-Doo.patch).

Configuration is stored in `$HOME/Doom/`, and save slots in
`$HOME/Doom/savegames/<base-game IWAD name>/`. These directories are created as
needed. The base-game name comes from the engine, so renamed WAD files do not each
get their own saves. `-config` and `-extraconfig` retain upstream's explicit-file
behavior. Configuration is written on normal quit, including the window's close
button. Closing a window does not automatically save the current level.

## Controls and limits

| Key | Default action |
|---|---|
| Arrow keys | Move forward/backward and turn |
| Ctrl | Fire |
| Space | Use/open |
| Shift | Run |
| Alt + arrows | Strafe |
| Comma / period | Strafe left / right |
| Escape | Menu, including save/load and quit |
| Enter | Confirm a menu selection |
| Tab | Automap |
| Number keys | Select a weapon |

Letters and punctuation are forwarded for cheats and save names. Key bindings
remain the engine's configuration values. Native repeats are ignored because the
engine tracks held keys and handles menu repetition. Focus changes and input
overflow release held keys; losing focus does not automatically pause the game.

Mouse capture follows Doom's gameplay callback: active levels capture; menus, pause
and demos release. Move to turn (vertical motion moves forward/backward); left fires,
right strafes and middle moves forward by default. Bindings and the menu's mouse
sensitivity use the engine's configuration values. `-nomouse` or `use_mouse 0` disables
capture. Mouse samples retain button transitions and sum adjacent movement; the adapter
consumes one sample per input poll and bounds each axis to ±32767 counts. Its bounded
sample backlog clears buttons on overflow. Capture/focus changes clear pending samples.
**Super+Escape** releases the pointer; click in the game to capture again. Losing focus
does not pause Doom. The [OS capture contract](../../DesktopOS/services/windows.md#relative-pointer-capture)
describes revocation and device limitations.

For unbounded turning in QEMU, launch with:

```sh
tools/run.py production aarch64 --relative-pointer
```

Capture the host pointer in the viewer too. The default absolute tablet supplies no
captured movement. The [SPICE viewer](../../DesktopOS/tools/utm/README.md) captures on click and
releases with Control+Option+G; Super+Escape releases the guest capture independently.

Music and multiplayer are unavailable. The current
keyboard protocol does not supply function keys or Pause, so their original Doom
shortcuts cannot be used. Save/load remain available through the menu. The caption
is always `Doom`; the window API has no title-update operation. `-gfxmode` accepts
only `rgba8888`, the engine's default 32-bit format used by the native window.
Vanilla engine limits and WAD compatibility still apply; this is not a modern
limit-removing source port.

## Sound effects

Attach an audio device when launching QEMU, then start Doom normally:

```sh
tools/run.py production aarch64 --audio coreaudio
# In Console:
/User/Apps/Doom/Doom -iwad /Home/Doom/doom1.wad
```

The same flags work on x86_64; host backends and WAV capture are described in
[the playback driver documentation](../../DesktopOS/drivers/audio.md#trying-playback).
Without an output device, or after a playback failure, the adapter logs a warning
and gameplay continues silently. It does not reconnect during that launch.
`-nosound`, `-nosfx`, or `snd_sfxdevice 0` prevent effects initialization. The default
`snd_sfxdevice 3` selects native PCM; PC speaker effects are unsupported.

[The sound module](src/audio.cpp) resolves `DS` lumps, including linked
effects and WAD replacements. [The mixer](src/mixer.cpp) decodes DMX
unsigned 8-bit mono PCM, validates its header, and trims the 16 padding samples
at each end. It supports up to 16 engine channels (Doom defaults to eight),
channel replacement/stop, and Doom's distance-adjusted volume and stereo separation.
Samples are linearly resampled at their declared rate; channels sum before S16
saturation. DoomGeneric's sound interface does not pass pitch to the backend.
There is no anti-alias filter or limiter.

Decoded effects are loaded on first use. `snd_cachesize` bounds retained decoded
cache bytes; inactive entries can be evicted to admit another effect. Active
channels retain their samples independently, so the cache budget is not a bound
on total playback memory. Invalid or missing effects do not start a channel.

One stereo S16 stream uses the [Audio service contract](../../DesktopOS/services/audio.md).
`snd_samplerate` defaults to 48,000 Hz and is clamped to the service's 8,000–192,000
Hz range. The producer sizes its queue from `outputPeriodFrames` and `outputRate` to keep
at least two service mixing periods of input ahead. Packets are normally at most
10 ms, bounded by the service's buffer capacity, and can grow when the queue
capacity requires it; `snd_maxslicetime_ms` and `snd_musiccmd` have no native
effect. A dedicated playback thread owns its executor, RPC transport, and shared
mapping, so presentation, sleep, and engine work do not suspend PCM production.
Engine hooks and playback synchronize only the mixer state; WAD lookup and
sample-cache work stay on the engine thread. Shutdown signals the playback
executor and joins the thread before releasing its state. The service adds its
own output buffering; no measured latency or uninterrupted-playback guarantee is made. Channel queries and
parameter changes refer to input being mixed; already queued PCM can still play.
The in-game effects slider controls engine volume; OS master volume applies in
the service. Normal quit stops the stream and releases the shared pool. It does
not wait for queued effects to play to completion.

## Music approaches (proposal)

The engine's [music module interface](../external/doomgeneric/doomgeneric/i_sound.h)
already has song registration, looping, volume, pause/resume and stop hooks. The
port selects no music module. Doom's music needs event sequencing and synthesis
before the resulting PCM can use Audio.

The recommended first backend is **software OPL**: adapt Chocolate Doom's
[MUS-to-MIDI conversion](https://github.com/chocolate-doom/chocolate-doom/blob/master/src/mus2mid.c),
MIDI sequencing, [OPL music module](https://github.com/chocolate-doom/chocolate-doom/blob/master/src/i_oplmusic.c),
and software OPL renderer. Its instruments come from the WAD's `GENMIDI` lump.
This would provide Doom's AdLib-style music without requiring a separate sound bank.
It needs a native PCM rendering adapter in place of the upstream platform backend,
bounded song parsing, instrument/voice handling, and sample-based event scheduling.

**SoundFont MIDI** is an alternative for General MIDI sound. A small candidate is
[TinySoundFont](https://github.com/schellingb/TinySoundFont), a single-file SF2
synthesizer; [FluidSynth](https://www.fluidsynth.org/api/Introduction.html) is a
larger option with a broader MIDI API. Either route needs MUS conversion, MIDI
event scheduling, and a user-supplied or separately licensed SoundFont. An initial
portability/dependency review and target CPU/memory measurements would determine
the choice. There is no OS MIDI service for these backends to use.

**Recorded replacement tracks** could use an explicit per-song WAV mapping and
the same PCM transport. This avoids synthesis but requires external recordings,
loop metadata and additional storage; compressed tracks would also require a
decoder. It would not provide music for arbitrary WADs by itself.

For either synthesizer, first normalize MUS/MIDI into owned, validated song data.
Render events against the audio sample clock, splitting PCM blocks at event
boundaries, and use a separate Audio connection for music so its volume,
pause/stop and song changes do not cancel sound effects. Keep this backend in the
Doom port initially. A shared synthesizer library or OS MIDI API should follow an
actual second client. Validate malformed input, note/controller ordering, tempo,
loop reset, pause/resume, volume and song replacement with deterministic host
checks, then capture title/level music alongside effects on both architectures.

## Integration and smoke checks

[The adapter](src/main.cpp) runs Doom outside a single-threaded executor.
Its drawing and sleep hooks run the window executor until their own operation
completes, servicing input and configuration watches. Audio initialization waits
for the separate playback thread to configure its stream; shutdown wakes and
joins that thread. Engine entry points are never called from those watches. Every acquired frame is fully initialized,
and borrowed Skia resources are destroyed before committing its lease. Resizing
retries presentation with a new frame under the [window contract](../../DesktopOS/services/windows.md#client-frames).

A bounded interactive smoke run presents the requested number of frames, then
quits normally and writes configuration:

```sh
/User/Apps/Doom/Doom -iwad /Home/Doom/doom1.wad -warp 1 1 --frames=120
```

`--frames` accepts 1 through 1,000,000 and counts accepted presentations, including
startup/wipe frames. `--help` prints native usage without opening a window or
requiring a WAD. Doom is not integrated into the OS test suite.

`./ports.py test doom` builds the port, then runs host checks without a WAD for
DMX validation and padding, signed output, panning and volume, channel replacement
and completion, saturation after summation, resampling across packet boundaries,
queue sizing and refill across output periods, and concurrent engine/playback access to the mixer.
The OS suite exercises the Audio service separately; it does not launch Doom.

On 2026-10-04, `./ports.py test doom --arch all` and
`./ports.py build --all --arch all` built both architectures against OS commit
`d75d30dd` and passed the host checks. The mixer and concurrent access checks also
passed ThreadSanitizer with:

```sh
/opt/homebrew/opt/llvm/bin/clang++ -std=c++23 -g -O1 -fsanitize=thread -pthread \
  doom/src/mixer.cpp doom/src/mixer_test.cpp -o /tmp/doom-mixer-tsan
/tmp/doom-mixer-tsan
```

An aarch64 production QEMU run on 2026-10-04 used a temporary data volume,
the shareware IWAD, 2560×1920 CPU drawing, and the WAV backend. It ran two
sound-enabled launches with `-warp 1 1 --frames=240` and `--frames=120`, fired
weapons in both, and ran a `-nosfx --frames=30` launch between them. All three
exited with status 0; the capture contained nonzero PCM, and `sound-tone 1`
subsequently reused the output device successfully. This checks guest playback,
thread startup/shutdown, and host capture; it does not establish speaker output
or real-hardware scheduling.

The OS's headless x86_64 HDA and aarch64 Virtio audio suites passed through
power-off on 2026-10-04. The updated port still needs audible validation on the
laptop. The independent producer removes game-thread scheduling from PCM
refills, but neither the port nor Audio promises real-time scheduling.
