# Audio through SDL3 and SDL3_mixer

What SDL3 3.4.22 and SDL3_mixer 3.2.6 decide per platform backend (CoreAudio, WASAPI,
PipeWire/PulseAudio/ALSA), what they leave to the game, and what to do. Read the area your ticket
names; the design section applies to all of them. Research for #72, 2026-10-22.

**Citations.** `file:line` points into `docs/reference/`, which `tools/dev/fetch-docs.sh` fills
from the pinned raw files in `tools/dev/reference-docs.txt` (block `# Audio research (#72)`): run
it first. Quoted text is verbatim (code joined across line breaks is marked `…`); where a claim is
not quoted, the pinned line range is the cited passage. Game code is cited from the repo root.
`[Wn]`, every source with its version and date, and the open questions and measurements (M1-M10)
are in **`docs/agents/sdl-audio-sources.md`**. Line numbers here are the current pins' (3.4.22,
3.2.6); the sources doc quotes 3.4.18 and 3.2.4, as researched.

**Spike facts this builds on** (K5; provenance `~/Developer/dxx-rebirth-spike/notes/T4.md`,
outside the repo; SDL3 3.4.18, SDL3_mixer 3.2.4 from Homebrew, FluidSynth 2.6.1):
- A U8 mono 22050 Hz effect panned with `MIX_SetTrackStereo` gains {1,0}, {0.5,0.5}, {0,1}
  measured RMS 0.360/0, 0.180/0.180, 0/0.360: the gains are plain linear multipliers.
- The Homebrew SDL3_mixer has the FLUIDSYNTH decoder and no TIMIDITY.
- A MIDI load with a missing SoundFont succeeds and plays silence.
- The disk driver wrote headerless raw PCM in the device format (that run: F32LE, 2 ch,
  48000 Hz, 1024 frames).

## Versions: SDL3 3.4.22, SDL3_mixer 3.2.6, FluidSynth 2.6.4

Pinned by #76 and #88 (2026-12-27). Against the unreleased changes the research listed [W2, W3]:

- **In the pins:** SDL_mixer `4aab76ed760c` "mixer: Lock tracks while mixing them." (as
  `2edc28031a5e`; area 4), and SDL `e72b27af4141`, the `SDL_LockAudioStream` doc: "when the
  stream's callback runs, SDL is holding both an internal mutex for the audio device and the
  stream's lock, in that order" (area 4).
- **Patched onto our pin: `c4cfa42f2348`** (`main`, 2026-10-13) "Fixed an audio crash when the
  device format changes at runtime": "potential crash if the format changes from F32 to non-F32
  without the work size growing, leaving mix_buffer NULL". 3.4.22 does not carry it;
  `toolchain.pins` applies it (`patches/sdl3-c4cfa42f2348.patch`) until a release does. Of the
  desktop drivers only WASAPI and JACK call `SDL_AudioDeviceFormatChanged*` for a device that is
  running, and JACK stays F32, so **the exposure is Windows**; CoreAudio, PulseAudio, PipeWire and
  ALSA set the format when the device opens. Line numbers here are the released file's
  (`sdl3/src/audio/SDL_audio.c`), which the patch shifts in the source we build.
- **New in 3.4.22:** opening a device may run a backend's `PostOpenDevice` step after the open;
  only the JACK backend has one.
- **Still `main` only:** SDL `36fed09edb7b` "audio: Don't force minimum device spec." (fix
  `ab5541ec5d43`). Not rechecked: SDL `0ccb0bf6269a` (`SDL_GetAudioDeviceProperties()`), SDL_mixer
  TiMidity SoundFont support (`359465af9ece`) and "cmake: support vendored fluidsynth".
- **FluidSynth 2.6.4** carries the fix for CVE-2026-111123 (2.6.3; `fluidsynth_test.sh`).
  SDL_mixer's FluidSynth decoder is byte-identical in 3.2.4 and 3.2.6.

**FluidSynth 2.6.1 to 2.6.4 changes what MIDI playback does:**

- The player merges the due events of all tracks by tick (`5f606c30`); before, it drained one
  track, then the next.
- A backward seek resets every track (same commit), and SDL_mixer loops a song by
  `fluid_player_seek(player, 0)` (`decoder_fluidsynth.c:409`).
- A zero Set Tempo fails the load (`b22ff26a`).
- The voice DSP and mixer were reworked (`7ac8e2bf`, `f51e95ff`, `99c523b1`).

**Measured** (#88, 2026-12-27): one synthetic format-1 song (five tracks with drums, sustain and
pitch bend), SDL_mixer's synth settings, FluidSynth's `VintageDreamsWaves-v2.sf2`, two 30 s passes
with `fluid_player_seek(0)` between. 2.6.4 against 2.6.1: peak within 0.01 dB, integrated loudness
and RMS equal in both passes; the sample difference is 36 dB below the signal (RMS). Not measured:
the game's songs and SoundFonts, and listening. `clip-check.sh`'s captures hold no MIDI (the demo
runs with `-nomusic` or CD files).

## 1. Latency and buffer size

**SDL does.** Picks the device buffer: `if (freq <= 22050) {` … `return 512;` …
`} else if (freq <= 48000) {` … `return 1024;` (`sdl3/src/audio/SDL_audio.c:161-164`), unless
`SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES` is set: "there is no promise you'll get the buffer size
requested. Many platforms won't honor this request at all, or might adjust it."
(`sdl3/SDL_hints.h:364-366`).

| Backend | Buffering at the pin | Honours the hint |
|---|---|---|
| CoreAudio (macOS) | AudioQueue (`SDL_coreaudio.m:728`): "we use THREE audio buffers by default" of `sample_frames` each (`:821-825`), more if one buffer is under 15 ms (`:813`, `:826-828`): about 64 ms queued at 1024@48k | Yes, directly |
| WASAPI | Shared mode only (`SDL_wasapi.c:686`). "IAudioClient3_InitializeSharedAudioStream only accepts the integral multiple of fundamental_period_in_frames" (`:814`), clamped to the engine's min..max (`:816`); else the device period (`:848-854`) | Within the driver's range: default 10 ms, smaller only with drivers that declare it [W4] |
| PipeWire | `PW_KEY_NODE_LATENCY, "%u/%i", device->sample_frames, device->spec.freq` (`SDL_pipewire.c:1196`), at least 32 frames (`:36`, `:1158-1159`); graph quantum default 1024, min 32, max 2048 (`pipewire/src/daemon/pipewire.conf.in:46-48`) | As a request; the graph decides [W5] |
| PulseAudio | `paattr.tlength = device->buffer_size;` with `PA_STREAM_ADJUST_LATENCY` (`SDL_pulseaudio.c:749-753`) | Yes, as a target [W6] |
| ALSA | `ctx->persize = ctx->device->sample_frames;` and "we target a double buffer" (`SDL_alsa_audio.c:1024`, `:1030`) | Near |

WASAPI's thread runs at MMCSS "Pro Audio" (`SDL_wasapi.c:933-936`); PipeWire's callback is off
the realtime thread (`SDL_pipewire.c:1088-1094`).

**Left to us.** Whether to set the hint. The SDL2 build used 1024 frames on the Mac and 2048
elsewhere, at 44.1 kHz (`similar/arch/sdl/digi_mixer.cpp:301-305`), so SDL3's default is equal or
lower. The migration guide: "most apps should not risk messing with the defaults"
(`sdl3/README-migration.md:217`).

**Recommendation.** Keep SDL's default; the SDL3 branch leaves out the `__APPLE__` buffer size.
Set the hint only if M1 shows trigger-to-ear latency over budget, with `SDL_SetHint` so a user's
environment variable still wins (area 8). Informs #45.

## 2. Format, rate and resampling

**SDL does.** Opens the device at the requested spec raised to at least S16, stereo, 44100 Hz
(`SDL_audio.c:1848-1854`, `SDL_sysaudio.h:41-43`): "These are just requests! The backend may
change any of these values during OpenDevice method!" (`SDL_audio.c:1846`). With no spec it uses
the device's own format: CoreAudio's nominal rate (`SDL_coreaudio.m:161`), WASAPI's mix format
(`sdl3/src/core/windows/SDL_immdevice.c:162-165`). "SDL's resampler uses a "bandlimited
interpolation" algorithm" (`SDL_audioresample.c:27`), 6 zero crossings with SIMD (`:34`).
SDL3_mixer: "on our end, we always work in float32 format." (`sdl3_mixer/src/SDL_mixer.c:787`);
"specifying a NULL spec is a reasonable choice" (`sdl3_mixer/SDL_mixer.h:388`).

**Platform catch.** On WASAPI a requested rate other than the mix rate goes to Windows: "favor
WASAPI's resampler over our own" (`SDL_wasapi.c:737`) adds `AUTOCONVERTPCM` and
`SRC_DEFAULT_QUALITY` (`:738-739`), under "we've gotten reports that WASAPI's resampler
introduces distortions" (`:733`). Microsoft lists only `EVENTCALLBACK` as a flag for
`InitializeSharedAudioStream` [W7], so a rate mismatch probably also loses the low-latency path
(inference; M2).

**Left to us.** The spec given to `MIX_CreateMixerDevice`; each sound's source format.

**Recommendation.** `MIX_CreateMixerDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, nullptr)`: native
device rate, one resample per source in SDL. Drop the SDL2-era "always request 44Khz"
(`digi_mixer.cpp:310-318`). Load effects as raw U8 mono at their own 11025/22050 Hz
(`MIX_LoadRawAudio`). R12 parity (M4) decides whether `DXX_FEATURE_INTERNAL_RESAMPLER*` stays on
SDL3. Informs #45, #46, #47.

## 3. Device change and hot-plug

**SDL does.** A device opened as the default follows it: "migrate any logical devices that were
opened as a default to the new physical device" (`SDL_audio.c:2442`), parked on a zombie device
until then (`:784`). Every desktop backend except ALSA reports default changes: CoreAudio
(`SDL_coreaudio.m:255`), WASAPI with role `eConsole` (`SDL_immdevice.c:36`, `:243`), PipeWire
`default.audio.sink` (`SDL_pipewire.c:628`, `:641`), PulseAudio (`SDL_pulseaudio.c:885-890`).
WASAPI re-activates a lost device (`SDL_wasapi.c:494-506`). On
`SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED` SDL3_mixer reformats its output and tracks
(`SDL_mixer.c:189-219`). PulseAudio and PipeWire let users move the stream
(`SDL_pulseaudio.c:775-779`, `SDL_pipewire.c:1200-1203`). CoreAudio's three buffers help
"Bluetooth headsets when recording and playing at the same time" (`SDL_coreaudio.m:823`).

**Left to us.** State that copies the device format. In the SDL2 build ADLMIDI is created at
`Mix_QuerySpec`'s rate and MVE converts to it; after a switch both would be wrong. The SDL3 build's
movie audio goes in at its own format (area 7), and ADLMIDI is not ported (area 6).

**Recommendation.** Always open the default device; no device picker. What produces audio does so at
a rate they choose into an `SDL_AudioStream`, so SDL converts after any switch. Log device name
and format at open and on each `SDL_EVENT_AUDIO_DEVICE_*` event. Sleep/wake and Bluetooth: M7.
Informs #45, #46, #47.

## 4. Threads, locks and #45's command queue

**SDL does.** The device thread takes the device lock, `SDL_LockMutex(device->lock);`
(`SDL_audio.c:1196`), then reads each bound stream with `SDL_GetAudioStreamDataAdjustGain`
(`:1228`), which takes that stream's lock and runs its get-callback. Stream calls take only the
stream lock, `SDL_LockMutex(stream->lock);` (`sdl3/src/audio/SDL_audiocvt.c:600`, `:1461`). So
the order is device, then stream, which `e72b27af4141` (Versions) documents; calling "into
something that wants to obtain the device lock" while holding a stream lock can deadlock.

**SDL_mixer 3.2.6 does.** Its locks are stream locks:
- **Mixer lock**: `SDL_LockAudioStream(mixer->output_stream);` (`SDL_mixer.c:108`), the
  device-bound output stream; `MIX_LockMixer` takes it (`:947-950`). The mix is that stream's
  get-callback (`:815`), so the mixer lock is held for the whole mix, inside the device lock.
- **Track lock**: `SDL_LockAudioStream(track->output_stream);` (`:120`). Track calls take only
  this one, e.g. `MIX_TrackPlaying` (`:2617`) and `MIX_SetTrackStereo` (`:2813`).
- The mix loop holds each track's lock while it reads and mixes it (`:582-621`, since
  `4aab76ed760c`); up to 3.2.4 a track call from the game thread raced the mix.

Order inside SDL_mixer: device, mixer, track. One path goes the other way: a fire-and-forget track
(`MIX_PlayAudio`) stopping under its track lock calls `LockMixer(mixer);` (`SDL_mixer.c:236`). A
stopped callback runs with the track locked (`:222-228`), on the mixing thread (`:367`) or on the
thread that stopped the track.

**Device-lock check.** The calls #45 needs (`MIX_PlayTrack`, `MIX_StopTrack`,
`MIX_SetTrackStereo`, `MIX_SetTrackGain`, `MIX_SetTagGain`, `MIX_TrackPlaying`,
`MIX_SetTrackLoops`, `MIX_SetTrackAudio`) and those #46 adds (`MIX_PauseTrack`,
`MIX_ResumeTrack`, `MIX_TrackPaused`, which take the track lock only, `SDL_mixer.c:2493-2509`,
`:2553-2569`, `:2624-2633`) make no device-level SDL call: in `SDL_mixer.c` those
appear only in mixer create/destroy and the format watcher (`:813`, `:867-873`, `:907-910`), and
track streams are never bound to a device. `MIX_SetTrackAudio` may create a stream
(`SDL_CreateAudioStream`, `:1614`) under the track lock; registering it takes only
`current_audio.subsystem_rwlock` (`sdl3/src/audio/SDL_audio.c:185-200`), and SDL releases that lock
before it takes a device lock (`:436-452`), so the order is track, then registry.

**Today's race.** `Mix_ChannelFinished(digi_mixer_free_channel)` clears bits of `channels` on the
audio thread (`similar/arch/sdl/digi_mixer.cpp:357-361`, `:388`) while the game thread reads and
sets them.

**Rules for #45.**
1. Every track change happens in one per-frame batch: `MIX_LockMixer`, apply the frame's
   commands, `MIX_UnlockMixer`, from `digi_sync_sounds()` (`similar/main/digiobj.cpp:588`) and
   each `event_process()` pass; `stop_all` commits at once, as `Mix_HaltChannel` stops. The
   held mixer lock keeps the mix out, so a frame's starts land on one sample frame.
2. Inside the batch only the calls listed above: no `MIX_PlayAudio`, no track create/destroy, no
   device or mixer-level calls. The game calls `MIX_SetTrackAudio` outside the batch.
3. No game callback on the mixing thread for effects: the game polls `MIX_TrackPlaying`. ADLMIDI's
   stream get-callback owns its player; control reaches it through an SPSC queue.
4. The TSan test uses `MIX_CreateMixer` and `MIX_Generate` on a second thread. `MIX_Generate`
   pulls the unbound output stream with `SDL_GetAudioStreamData` (`SDL_mixer.c:648-663`) and never
   takes a device lock, so it finds game-versus-mix races but cannot show a device-lock
   inversion; rule 2 is what prevents those.
   TSan sees only races between instrumented code: SDL and SDL3_mixer are not instrumented, so a
   race entered from their callbacks goes unreported (a planted stopped callback writing the
   game's playing bits ran on the mixing thread 143-266 times per run with no report). Rule 3 is
   held by `check.sh`'s `audio_callbacks` step instead (`tools/dev/check_audio_callbacks.py`).

Informs #45 (and its TSan step in ADR 5).

## 5. Tracks, panning law and channel counts

**SDL_mixer does.** "just call MIX_CreateTrack() in a loop, storing the pointers in an array"
(`sdl3_mixer/README-migration.md:160-161`). `MIX_SetTrackStereo`: "Negative gains are clamped to
zero; there is no clamp for maximum" (`SDL_mixer.h:2628`), on front left/right only. The
alternative, `MIX_SetTrack3DPosition`, normalises power:
`const float scale = 1.0f / SDL_sqrtf(gain_a * gain_a + gain_b * gain_b);`
(`sdl3_mixer/src/SDL_mixer_spatialization.c:171`), with OpenAL inverse distance (`:193`).

**The SDL2 baseline is linear too.** SDL2_mixer 2.8.2: `args->left_f = ((float) left) / 255.0f;`
(`sdl2_mixer/src/effect_position.c:2002`), `distance = 255 - distance;  /* flip it to our scale. */`
(`:2037`), `args->distance_f = ((float) distance) / 255.0f;` (`:2051`). The game opens
`AUDIO_S16` (`MIX_OUTPUT_FORMAT{AUDIO_S16}`, `digi_mixer.cpp:308`), so the S16 stereo path
applies: `Sint16 swapl = (Sint16) ((((float) (Sint16) SDL_SwapLE16(*(ptr+0))) *` …
`left_f) * dist_f);` (`effect_position.c:799-800`). The game calls
`Mix_SetPanning(channel, 255-mix_pan, mix_pan);` and
`Mix_SetDistance(channel, UINT8_MAX - fix2byte(volume));` (`digi_mixer.cpp:796-797`). So K5's
-6 dB centre is what players hear today.

**Recommendation.** The game computes `left = (255 - p) / 255 * v / 255`,
`right = p / 255 * v / 255` with `fix2byte`'s byte quantisation, as a pure kernel with a unit
test (R12 parity). Equal-power panning or 3D positions change the mix: a separate ticket. 64
tracks at start (`enumerated_bitset<64>`, `digi_mixer.cpp:320`); tags `sfx` and `voice`; digi
volume by `MIX_SetTagGain`; briefing ducking by the music track's gain. On a surround device
effects stay on front left/right (M8). Informs #45.

**Level (#46).** SDL3 effects and music play at SDL2's level: no master gain, no offset in the
gain kernel (on the 10 ms windows where neither build clips, SDL3 / SDL2 RMS is 0.995, measured at
3.4.18, 3.2.4 and FluidSynth 2.6.1 and not repeated). SDL2
clamps after each add, through sdl2-compat in SDL3's `SDL_MixAudio` (`SDL_mixer.c:137-160` in
SDL 3.4.22, the F32 case `:235-257`). SDL3_mixer adds `MIX_SetTrackStereo` tracks in float with
no clamp (`MixForcedStereoFloat32Audio`, `sdl3_mixer/src/SDL_mixer.c:506-526`, called at `:609`),
and the sum is clamped once on its way to S16. So the sample counts differ, but the share of
audio past full scale is about 15 % on both builds on the D2 autodemo (#103, the old pins). The fix, for
every build, is #104: fixed effects and music gains with the original's rules at 64 voices.
**R12 comparisons against SDL2 apply no offset.**

**Ducking differs from SDL2 (#46).** SDL2 (`titles.cpp`, `briefing_audio_play` and
`briefing_audio_stop`) sets the music to an absolute `MIX_MAX_VOLUME / 2` when a briefing voice
starts, whatever the player's music volume, holds it until `briefing_audio_stop` (`titles.cpp:742`),
and then sets `MIX_MAX_VOLUME`, not the player's volume. SDL3 halves the player's music volume
(`music_duck_gain`) while the `voice` track plays and restores the player's volume when the voice
ends. **R12 briefing comparisons**: at full music volume the two agree while the voice plays; at
a lower volume SDL3's ducked music is quieter than SDL2's, after the voice SDL3 returns to the
player's volume and SDL2 to full, and between the voice's end and `briefing_audio_stop` SDL2
stays ducked where SDL3 does not. Compare only the voice's span, at full music volume.

**Done in #104.** Every build shares one sound policy, `common/main/digi_policy.h`: 64 voices; a
new sound takes a free voice, else the oldest unprotected one; sound objects, loops and volumes
above `F1_0` are protected; the DOS pan law (near side at full level, centre at full level on both
sides, +6 dB per side against the linear law above); volumes capped at `F1_0`; loop points; a sound
whose object dies finishes. Effects play at 3/32 in their samples (16-bit at conversion, so every
slider step stays), music at 3/32 in its volume (`Mix_VolumeMusic` 2, 3, 5, 6, 8, 9, 11, 12 for the
menu's 1..8, rounded, `digi_music_volume`; `music_volume_gain`), the briefing voice at 3/32 too.
Ambience stops at a quarter of the voices the backend was granted (`digi_ambient_sound_limit`). **R12 comparisons against an
SDL2 build from before #104** expect a centred effect 14.5 dB lower (3/64 against 1/4 per side:
−20.6 dB gain, +6 dB pan law) and music 20.6 dB lower. `tools/dev/clip-check.sh` checks a harness
build for clipped samples and margin on the demo: an SDL3 build renders its mix with no device, frame
by frame (`DXX_DBG_AUDIO_RENDER`, `common/debug/audio_render.h`, at `DXX_DBG_FIXED_FRAMETIME=30`), so
two runs write the same bytes; an SDL2 build captures through the disk driver in real time.

## 6. Music: decoders, MIDI and SoundFonts

**SDL_mixer does.** "Native MIDI has been removed." (`sdl3_mixer/README-migration.md:33`).
FluidSynth takes the SoundFont from an IOStream or path property
(`sdl3_mixer/src/decoder_fluidsynth.c:121-129`), on Unix falls back to three system SoundFonts
(`:134-142`), and loads without one: "should we fail if there's no soundfont?" (`:145`). It reads
the whole SoundFont into memory per loaded song (`:166`) and parses it again at each track start
(`:322`). It sets `"synth.gain", 1.0` (`:290`); FluidSynth's default is 0.2 (`<def>0.2</def>`)
"to avoid the saturation of the output" (`fluidsynth/doc/fluidsettings.xml:150`, `:154`).
SDL2_mixer also reached 1.0 at full music volume: "Make 1.0 the maximum gain value"
(`sdl2_mixer/src/codecs/music_fluidsynth.c:265`): parity. Three property strings are internal
(`SDL_mixer_internal.h:229-231`): the SoundFont IOStream and path, and
`MIX_PROP_DECODER_FLUIDSYNTH_PROPS_NUMBER` (`"SDL_mixer.decoder.fluidsynth.props"`), a properties
ID whose entries become FluidSynth settings (`decoder_fluidsynth.c:191`, `:303`). That reaches the
look-ahead limiter of FluidSynth (`fluidsettings.xml:164-168`; it needs Signalsmith, which
`toolchain.pins` builds).

**Left to us.** ADLMIDI: "Mix_HookMusic => MIX_SetTrackAudioStream and set a get-callback on that
stream" (`sdl3_mixer/README-migration.md:343`). HMP to MIDI stays in the game. SDL1.2's `SDL_CD`
(`common/arch/sdl/rbaudio.cpp:52`) has no SDL3 counterpart; the CD jukebox is `jukebox.cpp`.

**Recommendation.** #46: check the SoundFont is readable before loading (on Linux a missing one
silently plays a system SoundFont); define the three strings locally. Keep `synth.gain` 1.0; the
limiter only if the saturation scan flags music (M6). ADLMIDI generates at its own fixed rate into
a stream (area 3). Song-start cost: M5. Informs #46.

**Done in #46.** `common/sdl/music_source.h` defines the three strings, checks the SoundFont
`-soundfont` names before every MIDI load, logs the decoder list at open and refuses MIDI when
no MIDI decoder is listed; a SoundFont must be RIFF form `sfbk`, and a song FluidSynth still
cannot start (it parses the SoundFont only at `MIX_SetTrackAudio`) is logged as "could not be
loaded" at that commit and runs no finished-song hook, as a failed load in SDL2; the song plays on the effect mixer's `music` track, halved while
the `voice` track plays (`music_duck_gain`). ADLMIDI is not ported: `adlmidi=none` is the
default, and an `sdl3=1` build with `adlmidi=runtime` plays MIDI through FluidSynth only.

## 7. Movie audio and video sync

**SDL2 build.** Video is paced by a wall-clock timer (`d2x-rebirth/libmve/mveplay.cpp`); audio
goes through an SDL2 `SDL_AudioStream` into a ring that a post-mix callback drains. The two clocks
are never compared.

**SDL3 build.** `PlayMovie` keeps the mixer open, with `-nosdlmixer` too, and stops what else
plays. The movie's segments go into one `SDL_AudioStream` in the MVE format on an untagged track of
`effect_mixer` (`common/sdl/effect_mixer.h`), so neither the digi volume's tags nor `stop_all`
reach it, and SDL_mixer resamples in the track. The track has 1 dB of headroom (`movie_gain`):
D2's movies peak just below full scale, and SDL's conversion overshoots by up to 0.15 dB. R12
comparisons of movies against SDL2 expect that 1 dB. The track plays with halt-when-exhausted off, since
SDL3_mixer by default stops a track that runs dry. Video keeps its wall-clock pacing;
`SDL_GetAudioStreamQueued` bounds the queue at 4 s (`movie_audio_lead_seconds`), past which
segments are dropped. Audio lags by the queue plus the device buffer (area 1): measure (M9) before
adding drift correction.

## 8. Silent, headless and test runs

**SDL does.** SDL3 falls back to the SDL2 variable: `result = SDL_getenv("SDL_AUDIODRIVER");`
(`sdl3/src/SDL_hints.c:99`). A named driver is the only one tried (`SDL_audio.c:990-1038`);
`dummy` and `disk` are demand-only: `if (bootstrap[i]->demand_only) {` … `continue;`
(`:1043-1044`; flags at `SDL_dummyaudio.c:131`, `SDL_diskaudio.c:180`). "Environment variables
are considered to have override priority." (`sdl3/SDL_hints.h:4867`). `MIX_CreateMixerDevice`
initialises audio itself (`SDL_mixer.c:863`). The disk driver writes raw PCM to
`SDL_AUDIO_DISK_OUTPUT_FILE`, default `"sdlaudio.raw"` (`SDL_diskaudio.c:30`); with no requested
spec it opens S16, stereo, 44100 Hz (`SDL_audio.c:702-711`).

**Pacing.** Both drivers sleep
`device->hidden->io_delay = ((device->sample_frames * 1000) / device->spec.freq);`
(`SDL_dummyaudio.c:52`, `SDL_diskaudio.c:123`), an integer: at 1024 frames and 48 kHz, 21 ms per
21.33 ms of audio, so at most about 1.6 % faster than real time (sleep overrun slows it). The
timescale hints `SDL_AUDIO_DISK_TIMESCALE` and `SDL_AUDIO_DUMMY_TIMESCALE`
(`SDL_hints.h:499`, `:526`) multiply that truncated value:
`device->hidden->io_delay = (Uint32)SDL_round(device->hidden->io_delay * scale);`
(`SDL_dummyaudio.c:58`, `SDL_diskaudio.c:129`). So they cannot remove the drift, and `0` gives a
zero delay: an unpaced run. Captures stay sample-exact either way.

**Recommendation.** #66: log `SDL_GetCurrentAudioDriver()` after the mixer opens; the game never
sets the audio driver with `SDL_HINT_OVERRIDE`. R12 captures record the device format
(`SDL_GetAudioDeviceFormat`) and align by content, not time. A timescale of `0` speeds captures
up but decouples audio from the game's clock: use it only where nothing compares against wall
time. Unit-level audio tests use `MIX_CreateMixer` + `MIX_Generate`: no driver, pacing or file.
Informs #66, #45, #46, #47.

## 9. Platform-only hints and their defaults

**What SDL does.** A hint or code path scoped to one audio driver, one platform or one decoder
build is inert on every other. The game runs on macOS (CoreAudio) and in the Linux container
(dummy driver, `PIPEWIRE`/`PULSEAUDIO`/`ALSA` absent), so a wrong default for WASAPI, PipeWire,
PulseAudio, ALSA or a non-Homebrew decoder set shows only on GitHub's Windows runner or on a
player's machine. `R/` = `docs/reference/`. The complete set, drawn at 3.4.18 / 3.2.4 and re-checked at 3.4.22 / 3.2.6 (the public headers' one
new hint is a PS2 one, and they add no property), drawn from
`R/sdl3/SDL_hints.h` (every audio hint, `:260-589`, plus the Android pair `:118`, `:145`),
the driver sources where a hint's reader lives, and the SDL3_mixer headers and decoder sources:

| Hint or behaviour (R/ line) | Scope | Default | The game sets | Owner |
|---|---|---|---|---|
| Driver order (`R/sdl3/src/audio/SDL_audio.c:28-99`, `:990`, `:1043-1044`) | Linux: PipeWire preferred, PulseAudio, PipeWire, ALSA; Windows: WASAPI (`DSOUND` is listed behind `#ifdef`, source not pinned); macOS: CoreAudio; `disk`, `dummy` demand-only | first driver that initialises; with none: "No available audio device" (`:1069`) | nothing; area 8's environment variable on CI | #66 |
| Open with no device (`R/sdl3/src/audio/SDL_audio.c:509`, `:1918-1927`) | all; hit on a Windows runner with no sound device (inference: not run) | "No default audio device available" | the audio module treats a failed open as "run silent" and logs it; CI Windows sets `SDL_AUDIODRIVER=dummy` in the workflow, not in the game (area 8) | #45, #66 |
| `SDL_HINT_AUDIO_DEVICE_STREAM_ROLE` (`R/sdl3/SDL_hints.h:444`; WASAPI branch `#if 0`, `R/sdl3/src/audio/wasapi/SDL_wasapi.c:765-783`; PipeWire `R/sdl3/src/audio/pipewire/SDL_pipewire.c:1134-1140`) | PipeWire (and Android AAudio); WASAPI ignores it | "Game" on PipeWire | default | #45 |
| `SDL_HINT_AUDIO_DEVICE_STREAM_NAME` (`R/sdl3/SDL_hints.h:399`; `SDL_pulseaudio.c:757-765`; `SDL_pipewire.c:1122-1132`) | PulseAudio, PipeWire | PulseAudio: "Audio Stream", ignoring app metadata; PipeWire: app metadata name, then identifier, then "SDL Audio Stream" | `SDL_SetAppMetadata` with the game's name before audio init; PulseAudio then still shows "Audio Stream", accepted | #45 |
| `SDL_HINT_AUDIO_DEVICE_APP_ICON_NAME` (`R/sdl3/SDL_hints.h:350`; `SDL_pipewire.c:1114-1117`) | PulseAudio, PipeWire | "applications-games" | default | #45 |
| `SDL_HINT_AUDIO_DEVICE_RAW_STREAM` (`R/sdl3/SDL_hints.h:464`; `SDL_wasapi.c:785-787`) | WASAPI, Windows 8.1+ | "0": the OS may process (recording-oriented) | default | none |
| `SDL_HINT_AUDIO_CATEGORY` (`R/sdl3/SDL_hints.h:314`; `R/sdl3/src/audio/coreaudio/SDL_coreaudio.m:421`) | iOS code only | no-op on macOS (Superseded table) | not set | none |
| `SDL_HINT_AUDIO_ALSA_DEFAULT_DEVICE`, `..._PLAYBACK_DEVICE`, `..._RECORDING_DEVICE` (`R/sdl3/SDL_hints.h:260`, `:278`, `:296`; `R/sdl3/src/audio/alsa/SDL_alsa_audio.c:347-352`) | ALSA | PCM named "default" | not set: a hint set in code would override the user's ALSA choice; the hint names remain the user's environment variables | none |
| `SDL_HINT_AUDIO_INCLUDE_MONITORS` (`R/sdl3/SDL_hints.h:589`; `SDL_pulseaudio.c:1088`; `SDL_wasapi.c:1007`) | PulseAudio; header says "only" PulseAudio but WASAPI reads it too, as "recording on playback devices" | false | default: the game opens the default playback device, never a list | none |
| `SDL_HINT_AUDIO_DISK_OUTPUT_FILE`, `SDL_HINT_AUDIO_DISK_INPUT_FILE` (`R/sdl3/SDL_hints.h:475`, `:486`; `SDL_diskaudio.c:30`) | disk driver | "sdlaudio.raw" / "sdlaudio-in.raw", relative to the working directory | R12 capture runs set an absolute output path per run; two runs in one directory overwrite each other | #66 |
| `SDL_HINT_AUDIO_DISK_TIMESCALE`, `SDL_HINT_AUDIO_DUMMY_TIMESCALE` (`R/sdl3/SDL_hints.h:499`, `:526`) | disk, dummy | "1.0" | area 8 | #66 |
| FluidSynth system SoundFont fallback (`R/sdl3_mixer/src/decoder_fluidsynth.c:133-142`) | `SDL_PLATFORM_UNIX` only | three fixed `/usr/share` paths when no SoundFont property is set; none on Windows | #46 passes its own SoundFont (area 6) so every platform behaves alike; whether macOS defines `SDL_PLATFORM_UNIX` is in a header not pinned, and the paths are absent there | #46 |
| Decoder set (`R/sdl3_mixer/SDL_mixer.h:340-352`, `:770-773`) | per build: Homebrew has FLUIDSYNTH and no TIMIDITY (spike facts); a Windows or container build may differ | fixed at `MIX_Init` by what the build links | at start-up log `MIX_GetAudioDecoder` for every index; #46 fails with a clear message when no MIDI decoder is listed, instead of the silent load of area 6 | #46 |
| `SDL_HINT_ANDROID_LOW_LATENCY_AUDIO`, `SDL_HINT_ANDROID_AAUDIO_INPUT_PRESET` (`R/sdl3/SDL_hints.h:118`, `:145`) | Android | "1" / unset | not a target | none |

**Rule.** The hints are process-wide and silent on the wrong driver, so the audio module sets
none of them to a platform-specific value; a hint in the module's code is a value the game wants
on every driver, set with `SDL_SetHint` (area 1) so the user's environment variable wins.
Platform differences enter only as logged facts (driver name, device format, decoder list) and as
the open-failure fallback above.

**Recommendation.** #45 sets `SDL_SetAppMetadata` and nothing else from this table, and treats
a failed device open as silent play. #46 supplies its own SoundFont and checks the decoder list.
#66 documents the disk path and the Windows-runner driver. On an SDL or SDL3_mixer pin bump, re-read
`SDL_hints.h`'s audio hints, the driver `bootstrap` list and the SDL3_mixer property lists, and add
any new platform-scoped item here.

## Superseded or inaccurate advice

| Advice | Status | Applies to us? |
|---|---|---|
| `SDL_HINT_AUDIO_DEVICE_STREAM_ROLE` maps to WASAPI categories (`SDL_hints.h:421`) | WASAPI code is `#if 0`: "Setting AudioCategory_GameChat breaks audio on several devices" (`SDL_wasapi.c:765-783`) | No effect on Windows; PipeWire defaults to "Game" (`SDL_pipewire.c:1134-1140`) |
| `SDL_HINT_AUDIO_CATEGORY` "on iOS and macOS" (`SDL_hints.h:299`) | AVAudioSession code is iOS-only (`SDL_coreaudio.m:312`); Apple lists no macOS [W8] | No-op on macOS |
| SDL2 `SDL_AudioSpec.samples`, `SDL_LockAudio`, `SDL_OpenAudio` | Removed (`README-migration.md:205`, `:217`) | Upstream SDL2 code only |
| `SDL_SOUNDFONTS` / `Mix_SetSoundFonts` | Removed; per-load property (`sdl3_mixer/README-migration.md:404`) | #46 |
| Microsoft: Real-Time Work Queues instead of own threads [W4] | SDL keeps its own MMCSS "Pro Audio" thread | SDL's choice |
| FluidSynth web settings page [W9] | Shows 2.5.4, older than the pin | Use `fluidsettings.xml` at the pin |
| PulseAudio doxygen [W6] | Shows 16.0; 17.x not checked | Low risk: SDL prefers PipeWire ≥ 1.0 (`SDL_pipewire.c:1342`) |

## Design: one deep audio module

The game already has a real seam: `sound_function_table_t` (`similar/arch/sdl/digi.cpp:65-77`,
tables at `:154-178`) with two adapters, `digi_audio` and `digi_mixer`. Keep it as the
interface; put the SDL3 implementation behind it as a fork module (ADR 3: upstream files get
`#elif SDL_MAJOR_VERSION == 3` branches that call it; ADR 5: SDL userdata casts only in
`sdl_wrap_audio.cpp`).

- **Interface.** The table's ten functions, music (play, stop, pause, volume) and
  `commit_frame()` at two points: the end of `digi_sync_sounds()`, and the start of every
  `event_process()` pass (`common/sdl/audio_frame.h`), since menus and briefings never run
  `digi_sync_sounds()`. Callers learn nothing about tracks, locks, rates, decoders or devices.
- **Depth.** Behind it, everything areas 1-8 recommend. Leverage: every `digi_*` caller and the
  four tickets use it unchanged. Locality: gains, locking and device handling each live in one
  place.
- **Seam to the audio thread.** The per-frame batch and `SDL_AudioStream` puts, under area 4's
  rules.
- **Adapters at the internal seam.** `MIX_CreateMixerDevice` in the game, `MIX_CreateMixer` and
  `MIX_Generate` in tests: two adapters behind the same `MIX_*` calls, a real seam.
- **Platform differences only through SDL** (areas 1, 2, 8): no `__APPLE__` / `_WIN32` /
  `__linux__` in game audio code.
