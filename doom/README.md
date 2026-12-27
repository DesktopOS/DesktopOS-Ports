# Doom

This port builds [DoomGeneric](../external/doomgeneric) as the `Doom` bundle for
aarch64 and x86_64. It uses native windows, keyboard and mouse events, monotonic timing and
libc file operations, PCM sound effects, and software AdLib music through the Audio
service. The engine renders in software at 320×200; Skia scales its
image to a centered 4:3 rectangle with nearest-neighbor sampling and black bars.

## Building and installing

```sh
./ports.py build doom --arch all
```

stages `out/<arch>/Doom/Doom`, with a `Manifest.json` declaring the services it opens,
`windows` and `audio` (see `USES` in [port.py](port.py)), and its launcher entry
(`APPLICATION`), and `Icons.icons`, compiled from [icons/doom.svg](icons/doom.svg), a one-eyed
red demon after the cacodemon. Copying the `Doom` directory
into `/User/Apps` installs it. For a QEMU run, with the machine stopped, this installs it and a WAD in the
production build's data volume:

```sh
./ports.py install doom --entry /Home/Doom/doom1.wad doom1.wad
```

The [build](meson.build) compiles upstream's `SRC_DOOM` list, less the X11 frontend,
with upstream's warnings off, and links it with the adapter in [src](src). The
[patches](patches) change upstream for normal exit, console and Logger errors, writable
configuration and save paths, IWAD discovery, native mouse polling and capture, and
sound and music module selection without SDL. The multiplayer backend is not enabled.

[libADLMIDI 1.6.2.1](../external/libadlmidi) is pinned as a submodule and built with
its own CMake targets and the SDK toolchain. Its sequencer, DOSBox OPL3 emulator,
and support code are statically linked into `Doom`; the executable's shared-library
dependencies all come from the SDK. The build disables embedded instrument banks,
other emulators, the HQ resampler, and XMIDI support. No SoundFont or separately
installed synthesizer is needed. Upstream Doom carries its
[GNU GPL license](../external/doomgeneric/LICENSE); libADLMIDI's component licenses
are described in its [README](../external/libadlmidi/README.md#license).
The bundle includes license texts in `Licenses/`; game data is separate.

## Game data and launch

Supply a Doom IWAD separately. No game data is bundled or downloaded by the build.
Put a conventionally named WAD, such as `doom1.wad`, `doom.wad` or `doom2.wad`, in
`/Home/Doom`, then open the launcher (Super+Space), type `Doom` and press Enter, or choose
it under **Apps**. Names are case-insensitive
when identifying the game, but filesystem lookup uses the actual filename.

From Terminal the program is `Doom`, on the path as
[every installed bundle is](../README.md#installing):

```sh
Doom -iwad /Home/Doom/doom1.wad
Doom -iwad /Home/Doom/doom2.wad -warp 1
```

Automatic discovery searches the current directory, `DOOMWADDIR` if set, then
`$HOME/Doom`. An absent or empty `HOME` uses `/Home`. `DOOMWADPATH` is not parsed.
The engine's IWAD preference determines which game starts when several are found;
use `-iwad` to select one. See [the upstream search implementation](../external/doomgeneric/doomgeneric/d_iwad.c)
and [the patch](patches/0003-Search-the-working-directory-DOOMWADDIR-and-HOME-Doo.patch).

Configuration is stored in `$HOME/Doom/`, and save slots in
`$HOME/Doom/savegames/<base-game IWAD name>/`. These directories are created as
needed. Opened from the launcher, Doom sees only `/Home/Doom` of the home directory, which its
manifest declares (see [opened programs](https://github.com/desktopos/DesktopOS/blob/master/library/loader.md#opened-programs)), so
WADs elsewhere, or with `HOME` naming another directory, are found only when it is started from a
terminal. The base-game name comes from the engine, so renamed WAD files do not each
get their own saves. `-config` and `-extraconfig` retain upstream's explicit-file
behavior. Configuration is written on normal quit, including the window's close
button. Closing a window does not automatically save the current level.

The window asks to open fullscreen. Super+Enter takes it in and out of fullscreen,
and where it was when Doom last closed outweighs the request
([where windows go back to](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#where-windows-go-back-to)):
a window taken out of fullscreen opens that way next time. Floating, it asks for
960×720.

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
does not pause Doom. The [OS capture contract](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#relative-pointer-capture)
describes revocation and device limitations.

For unbounded turning in QEMU, launch with:

```sh
tools/run.py production aarch64 --relative-pointer
```

Capture the host pointer in the viewer too. The default absolute tablet supplies no
captured movement. The [SPICE viewer](https://github.com/desktopos/DesktopOS/blob/master/tools/utm/README.md) captures on click and
releases with Control+Option+G; Super+Escape releases the guest capture independently.

Multiplayer is unavailable. The current
keyboard protocol does not supply function keys or Pause, so their original Doom
shortcuts cannot be used. Save/load remain available through the menu. The caption
is always `Doom`. `-gfxmode` accepts
only `rgba8888`, the engine's default 32-bit format used by the native window.
Vanilla engine limits and WAD compatibility still apply; this is not a modern
limit-removing source port.

## Sound effects

Attach an audio device when launching QEMU, then start Doom normally:

```sh
tools/run.py production aarch64 --audio coreaudio
# In Terminal:
/User/Apps/Doom/Doom -iwad /Home/Doom/doom1.wad
```

The same flags work on x86_64; host backends and WAV capture are described in
[the playback driver documentation](https://github.com/desktopos/DesktopOS/blob/master/drivers/audio.md#trying-playback).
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

Effects use one stereo S16 stream through the [Audio service contract](https://github.com/desktopos/DesktopOS/blob/master/services/audio.md).
`snd_samplerate` defaults to 48,000 Hz and is clamped to the service's 8,000–192,000
Hz range. The stream is an
[interactive](https://github.com/desktopos/DesktopOS/blob/master/services/audio.md#latency) one, so an
effect is heard soon after it starts, and its thread is scheduled for that. The producer sizes its queue
from `outputPeriodFrames` and `outputRate` to keep
at least two service mixing periods of input ahead, in packets of one period or 10 ms, whichever is
shorter: two of 5 ms for effects. Packets are bounded by the service's buffer capacity, and can grow
when the queue capacity requires it; `snd_maxslicetime_ms` and `snd_musiccmd` have no native
effect. A dedicated [playback thread](src/playback.cpp) owns its executor, RPC transport, and shared
mapping, so presentation, sleep, and engine work do not suspend PCM production.
Engine hooks and playback synchronize only the mixer state; WAD lookup and
sample-cache work stay on the engine thread. Shutdown signals the playback
executor and joins the thread before releasing its state. The service adds its
own output buffering; no uninterrupted-playback guarantee is made. Channel queries and
parameter changes refer to input being mixed; already queued PCM can still play.
The in-game effects slider controls engine volume; OS master volume applies in
the service. Normal quit stops the stream and releases the shared pool. It does
not wait for queued effects to play to completion.

## Music

Music plays by default with an attached audio device. `-nomusic` or
`snd_musicdevice 0` disables music; `-nosfx` leaves music enabled and `-nosound`
disables both. Music device values 2–9 select the same software OPL backend.
PC speaker and CD audio are unsupported. `snd_musiccmd` has no native effect.
The menu's music slider controls music independently of effects; the OS master
volume controls both streams.

[The music module](src/music.cpp) accepts MUS and MIDI WAD lumps of at most
16 MB. [The synthesizer adapter](src/synth.cpp) supplies all 128 melodic
instruments and percussion notes 35–81 from the WAD's `GENMIDI` lump, including
PWAD replacements. It validates the bank signature and instrument table, and
MUS event ranges and delays, then lets libADLMIDI parse and own the song events.
A missing or invalid bank disables music with a warning; an invalid song does
not play. No WAD data is borrowed by the playback thread.

libADLMIDI sequences events against rendered samples, including MIDI tempo changes,
controllers, pitch bends and percussion. Two emulated OPL3 chips provide voice
capacity for Doom's instruments, including double-voice instruments. This is
FM music rather than SoundFont synthesis, and does not promise exact vanilla
DMX voice allocation or sound. The adapter uses conservative fixed voice lifetimes
instead of measuring every instrument's envelope. GENMIDI's delayed-vibrato flag
is not implemented. SoundFont loading, hardware MIDI output, recorded replacement
tracks, reverb and chorus effects are not provided.

Music has its own Audio connection, pool, executor and producer thread, at the
same clamped `snd_samplerate` as effects. It asks for the service's latency for playback, which it
has while music plays alone; effects make the output interactive for both. Pause produces silence without advancing
song time; resume continues that position. Muting keeps time advancing. Playback
supports looping, stop, song replacement and natural completion. Starting a song
resets its synthesizer and sequencer state. Rendering and engine controls share a
mutex; registration parses a new player on the engine thread before publishing
its handle. Stop and unregister detach it before freeing it. Controls affect PCM
being produced; input already queued with Audio can still play. Music failure
does not cancel the effects stream, and neither stream reconnects during a launch.

## Integration and smoke checks

[The adapter](src/main.cpp) runs Doom outside a single-threaded executor.
Its drawing and sleep hooks run the window executor until their own operation
completes, servicing input and configuration watches. Audio initialization waits
for each independent playback thread to configure its stream; shutdown wakes and
joins both threads. Engine entry points are never called from those watches. Every acquired frame is fully initialized,
and borrowed Skia resources are destroyed before committing its lease. Resizing
retries presentation with a new frame under the [window contract](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#client-frames).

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

Neither the port nor Audio promises real-time scheduling.
