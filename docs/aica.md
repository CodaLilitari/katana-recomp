# Native AICA/Shinobi transport

This is a clean-room host-protocol implementation, not an ARM CPU emulator and not Sega SDK code. The observed behavior comes from Demolition's US v1.001 `1ST_READ.BIN` (SHA-256 `5a2e46e7b4c0937837923552592319b00f06cf49e433a7da97e24327efbace0f`). The implementation is in `runtime/src/kr_aica.c`; focused tests are in `tests/test_aica.c`. What the driver does with the chip's 64 voices is in [a file of its own](#voices-for-native-code), which a game's native code can use without any of the rest.

## Observed interface

AICA RAM is 2 MiB. During initial driver setup at `0x8C0D3C04`, the host reads interface offsets from AICA RAM and caches their converted addresses:

| AICA RAM offset | Purpose | Initial observed value |
| --- | --- | --- |
| `0xC8` | request doorbell offset | `0x0000B400` |
| `0xD0` | request-ring offset | `0x0000B200` |
| `0xE4` | response-stream offset | `0x00000BEC` |
| `0xE8` | table of 64 channel cursors | `0x00000C34` |
| `0xEC` | first free sound RAM byte | zero before startup, `0x00030040` after release |

The runtime accepts aligned, non-overlapping ring and doorbell offsets within RAM, beyond the observed header ending at `0xF0` (exclusive). This bounds check is a conservative implementation choice. The request ring has 32 entries of 16 bytes. A zero low 16-bit word means that an entry is free; a nonzero value is its command/occupied status. The host writes four words to an entry and then writes 32-bit `0xFFFFFFFF` to the doorbell. The native consumer accepts entries in order, clears only the low 16-bit status, and preserves all payload bytes.

Initially observed commands are CD pan `0x36` (`0x7F000036`) and CD volume `0x35` (`0x60600035`). Sofdec digital-audio setup subsequently uses `0x90` (open), `0x30` (loop points), and other requests including `0x91`, `0x96`, `0x97`, `0x9D`, and `0xAC`. Transport completion is implemented for every command; unknown command effects produce bounded diagnostics rather than fabricated responses.

`KR_LOG_AICA=1` makes a runner print every request as it is consumed: `sound request cycle=N` and the entry's four 32-bit words. A game repository can tabulate that to see which commands, channels, formats and values its game sends; OpenDemolition's [sound page](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/sound.md) is one. In Demolition every effect is an open (`0x90`) followed by `0xAD` on the same channel; [the table below](#playback-position) has what that does to the cursor.

## Reset and the sound heap

The host sets bit 0 of physical `0x00702C00`, copies the driver and clears the bit. Writes during reset are ordinary RAM stores. The native implementation recognizes the measured AUDIO64 interface by its doorbell, ring, response and cursor offsets and requires an unset heap word. On release it publishes `0x30040` and clears the 64 cursors. Other layouts do not get this reservation. A new reset or a write to the request, doorbell or position header invalidates the active cursor state.

**How the boundary was measured.** On 12 December 2026 a private black-box test loaded the US disc's 19,180-byte `AUDIO64.DRV` (SHA-256 `5f99adacb1af9c0648d9b64fdf48a4a6dc17d566bbafa105577da48ce891cb51`) at address zero in Unicorn 2.1.4 ARM little-endian mode. The fixture supplied 2 MiB of zeroed RAM and flat register storage at ARM `0x800000`–`0x80FFFF`, with a two-million-instruction limit. A memory-write hook observed a 32-bit write of `0x30040` at `0xEC` from PC `0x154`. The runtime has no dependency on that tool, the driver binary or an ARM interpreter. This is a measurement of one driver layout.

**Correction to the initial trace.** The later `0x17DC8`-byte copy at `0x8C05B2C8` is the allocated `/SHELL/SOUNDS.SND` bank (LBA 375489, 97,736 bytes). The earlier “replacement driver” interpretation was wrong. The allocator reads the first free byte after reset at `0x8C0D3CFA`. When that field was zero it returned the start of sound RAM, overwriting the request ring and changing the cursor offset from `0xC34` to the unaligned `0x4449`. The corrected run records `0xA0830040` at both the heap base `0x8C1B44F8` and destination `0x8C202910`. This removes the former workaround that cleared status bytes during arbitrary uploads.

## Playback position

The read path at `0x8C0D0CE6` uses the word at `0xE8` plus four times the channel number. At `0x8C0D3230` the host rejects an unaligned source. Restoring the table alone allowed polling but left the decoder in state 4 after two YUV textures. Timed cursors advanced the stream without an input script. A diagnostic trace saw the inner player reach 6 and the outer player reach 3 at the end of the first logo.

| Request | Cursor behavior | Host evidence |
| --- | --- | --- |
| `0x90`, `0x91` | Open or clear a channel. Open carries channel byte 2, sound address or offset, byte length, format and a high-byte-first pitch word. | `0x8C0D1A4E`, `0x8C03EA54` |
| `0x30` | Loop in samples from start inclusive to end exclusive. The observed PCM16 buffer has 16,384 bytes and 8,192 samples. | `0x8C0D1206`, `0x8C03E644` |
| `0x9C`, `0x9D` | Start or stop a mask. Word at +4 selects channels 32–63 and +8 selects 0–31. | `0x8C0D179C`, `0x8C03E7DA`, `0x8C03E892` |
| `0xAC` | Apply the old pitch up to this tick, then change fraction and octave. | `0x8C0D1B40`, `0x8C0D1644` |
| `0x93` | Play one channel from its first sample. Bit 0 of the word at +8 loops; a word at +12 that is not zero moves the loop first (start in its low half, end in its high half). | [The driver](#what-the-driver-does-with-each-request), `0x3D24` |
| `0xAD` | Start an effect: that play, looping when the word at +12 is not zero, and then a one-shot marker at the position in the low half of the word at +8 if that is not zero. Level, pan and send in the same request do not move the cursor. | The driver, `0x41BC`; Demolition's request trace |
| `0x95`, `0x96`, `0x97` | Acknowledge send, level and pan requests. These do not move the cursor. | `0x8C03EB66`, request trace |

Each tick is derived from absolute SH-4 virtual cycles at 200 MHz and the 44,100 Hz output clock. Pitch scales the sample step by `(1024 + fine) / 1024 × 2^octave`. The encoded octave is a signed four-bit value. An 18-bit fractional phase preserves the finest step down to octave −8. See the [AICA channel overview](https://iamsh4.github.io/dc-manatee/channel.html) and the conversion constants at `0x8C0D176C` and `0x8C0D177C`. See also the [Dreamcast memory map](https://mc.pp.se/dc/memory.html).

The position advances on cursor reads, pitch changes and key-off. Voices with an armed marker also advance at runtime event checks. Channel formats determine length only. The cursor model decodes nothing; [the mixer](#the-mixer) is separate and changes none of this. Stop freezes the position and restart begins at zero. This is a deterministic model of the observed host interface. It does not claim hardware-exact timing.

## Stream callbacks

Request `0x92` sets a one-shot sample marker for the channel in byte 2. The word at +4 selects a position. The model detects crossings even when no poll lands exactly on the marker. The loop end fires at the wrap. A new request arms the next marker. Request `0x94` stops a channel and cancels its outstanding marker. A mask start with byte 2 set to `0xFF` permits full-buffer looping in the observed stream path.

**Measurement.** Using the same private fixture as the heap test, a channel 12 open with 4,096 bytes of format 3, pitch word `0x7800`, mask stop and mask start was followed by alternating markers at 4,096 and 8,192. The test fed a synthetic moving sample index to the ARM-side monitor at `0x802814`, wrapping at 8,192. A step of 16 produced notifications at 4,096 and zero. A step of 23 produced them at 4,117 and 19. The driver wrote the channel byte at `0xBEC`, advanced the response pointer at `0xE4` to `0xBED`, and wrote `0x20` to `0x8028B8`. The moving-index result constrains a crossing model. It does not establish precise timing, stalled-monitor behavior or all flag semantics.

**Host path.** The host submits events through `0x8C0D2098`. The handler at `0x8C0D35A4` acknowledges the source and the path through `0x8C0D7B60` consumes a byte ring and calls the stream handler at `0x8C0D7330`. The latter can request another event. These addresses are evidence for the test build only. The runtime uses the protocol, with no guest PC hooks.

| SH-4 physical address | Modeled bit 5 |
| --- | --- |
| `0x007028B4` | Interrupt enable |
| `0x007028B8` | Pending, including while disabled |
| `0x007028BC` | Acknowledge on write of one |

Enabled pending events assert Holly external bit 1. See [KallistiOS AICA events](https://kos-docs.dreamcast.wiki/group__asic__events__spu.html) for the distinction between sound IRQ and DMA. Clearing Holly status alone does not acknowledge this source. The runtime polls outside the active interrupt handler so the host can drain its ring. The model reserves one byte of the 64-byte ring to distinguish full from empty, defers excess notifications until acknowledgement and tracks one ready event per channel. These are implementation choices for the observed single-consumer path. Hardware overflow behavior and exact service latency remain unverified.

## What the driver does with each request

Read from `AUDIO64.DRV` version 1.90h.2 (the 19,180-byte file named above) on 14 December 2026, by disassembling its request loop at `0x30E8` and the handlers its two jump tables lead to. The driver keeps a copy of each channel's settings (0x48 bytes at `0x127C`, reset from a template at `0x1234`) and hands the whole copy to the sound chip at key-on. It adds almost nothing of its own: the values in a request are the chip's values.

| Request | Handler | What it does |
| --- | --- | --- |
| `0x90` open | `0x3C18` | Resets the copy to the template, then stores the sample address, the format (byte 12) and the pitch word (bytes 13 and 14). Length becomes a count of samples: bytes halved for format 0, doubled for formats 2 and 3 |
| `0x91` close | `0x3CB4` | Resets the copy. The chip is not touched, so a sounding voice plays on |
| `0x30` | `0x34E4` | Loop start (word 1) and loop end (word 2) in the copy, 16 bits each |
| `0x96` level | `0x4078` | Byte 3 goes to the chip as it is: attenuation, 0 loudest |
| `0x97` pan | `0x40BC` | Byte 3, 0 to 31. 16 to 31 go to the chip unchanged; 1 to 15 become 16 minus the value; 0 becomes 15. So 0 and 1 are fully right, 16 is the centre and 31 is fully left |
| `0x95` | `0x4010` | Effect send and direct send level, four bits each |
| `0xAC` pitch | `0x412C` | Octave (word 2) and fraction (word 1), to the copy and to the chip |
| `0x92` | `0x3CE4` | Stores a position for a one-shot event and arms the channel |
| `0x93` play | `0x3D24` | Optional loop points (word 3: start in the low half, end in the high half), the loop flag, then the whole copy to the chip and key-on |
| `0xAD` | `0x41BC` | **Level (byte 3), pan (byte 4), sends (bytes 5 and 10), an optional event position (bytes 8 and 9), then the play of `0x93`, looping when word 3 is not zero.** One request that starts an effect |
| `0x9C`, `0x9D` | `0x3E6C`, `0x3F38` | Key-on or key-off for every channel in a 64-bit mask, together. Byte 2 bit 0 of `0x9C` is the loop flag |
| `0x94` | `0x3FBC` | Key-off for one channel |
| `0x35` | `0x33DC` | The disc's level, left (byte 2) and right (byte 3): the top four bits of a 7-bit value, on the 3 dB scale where 15 is full and 0 is off |
| `0x36` | `0x340C` | The disc's pan, left (byte 2) and right (byte 3), each 0 (left) through 64 (centre) to 127 (right). The driver keeps the top five bits and folds them onto the chip's pan scale |
| `0x3E` | `0x3454` | The disc input as the driver leaves it when it starts: both levels off, the two pans at opposite ends. A game sets level and pan before it plays a track |

The template gives every voice an instant attack, no decay, the fastest release, no LFO, the filter switched off, full direct level, centre pan and no effect send. In the two Demolition cases surveyed, no request changes any of that. So a voice there is a sample, a rate, a level, a pan and a loop.

## The mixer

[`kr_mixer.c`](../runtime/src/kr_mixer.c) turns those requests into sound. `kr_aica.c` hands it each request in the driver's own order and asks it to render up to the present tick of the 44.1 kHz clock: before every request, at every event check, and **before every store into sound memory**, because a game refills a stream's buffer close behind the playing position (without that, the logo movies clicked once per video frame). It is switched on by giving it a sink. The headless runner does that for `KR_AUDIO=FILE.wav` and prints `audio frames=N peak=P fnv64=H` at the stop; the play front end sends the samples to SDL3.

The requests carry the sound chip's units, so the mixer uses the chip's scales, as its user manual tabulates them: level in 0.375 dB steps, pan and send in 3 dB steps, pitch as 44.1 kHz times two to the octave times (1024 + fraction) / 1024, 16-bit and 8-bit samples, and the 4-bit Yamaha ADPCM whose decoding formula the manual gives. Format 3 is the same ADPCM without the restart at the loop, for streams. A key-off is a 3.6 ms fade. Samples are interpolated linearly. All arithmetic is integer, so a scripted run gives the same samples on every host. **That is all of the chip there is**: no registers, no envelope generator, no LFO, no filter, no DSP, no ARM code.

**An optional ramp.** A level, pan or send request takes effect on the next sample, which is what the request says and what reference digests are made with. When the step is large and lands in the middle of a waveform it clicks: Coda found one in Demolition where a pan request takes a voice's right side down by about 15 dB at once. `kr_mixer_set_ramp(N)` makes such a change arrive in a straight line over N output samples, from what is heard to the new setting; a start is never ramped. It is off unless asked for: `KR_AUDIO_RAMP=N` in the headless runner (the audio line then ends `ramp=N`), `--ramp MS` in the play front end. In Demolition's `steer` render a 2 ms ramp (88 samples) changes 1.1% of the samples and takes the largest step at that pan request from 9,848 to 438. **Whether the console's chip smooths such a change is not known here**, so this is offered as a listening comparison, not as a correction.

**The disc's audio** comes in as a second input. [`kr_disc.c`](../runtime/src/kr_disc.c) is asked for the next samples of whatever the drive is playing, from the track files [`dcdisc.py audio`](chd.md#audio-tracks) writes, and they are mixed at the level and pan of requests `0x35` and `0x36`. The drive's state changes are mixed in order too: a play, pause, resume or stop first renders everything up to that moment. A track with no file plays as silence in the same time, so a run without the files is the run with them, minus the music. The delay of a real drive before a track starts is not modelled: the first sample sounds when the play command is sent.

Rendering changes nothing the game can see: with and without `KR_AUDIO`, the runner's whole trace for Demolition's `steer` case is identical apart from the audio line.

**The cursor has to move for effects too.** Until 14 December 2026 the cursor model ignored `0xAD`. The mixer played those effects, but for the game their positions stayed at zero and the event it had asked for, ten samples before the end, never came. Demolition then never retired a voice. In its `steer` case it took a new channel for every effect until all 64 had been used, after which 72 starts landed on channel 28, and it went on sending level and pan every frame for effects that had ended a minute earlier: 49,580 level requests in the run, against 9,126 with the cursor moving. With `0xAD` and `0x93` in the cursor model the same run keeps its effects on channels 0 to 17, and its close requests go from 86 to 147. One thing did not change: a 73 ms sample that the game starts again on almost every frame for about a second at a time (70 quick restarts before, 68 after). Coda heard it in the earlier render as rapid electronic chatter, and counted 61 of the 72 starts cut off by the next one. Whether a console does the same is open. It is a change the game can see, so a game project's references change with it.

### Optional HD output

The reference path is still the integer 44,100 Hz mixer. Select `--hd-audio` in the player, or set `KR_AUDIO_HD=1` alongside `KR_AUDIO=FILE.wav` for a recording. Both use [the same filters](../runtime/src/kr_mixer_hd.h). A program embedding the mixer calls `kr_mixer_set_hd(1)` before reset, opens its sink at `kr_mixer_output_rate()` and calls `kr_mixer_finish()` at the end of a recording. This is a local listening option. It makes no claim about the original hardware.

- The driver, the voice cursors, the disc, the optional preclip callback and the level ramp all keep the 44,100 Hz clock. The resampler follows each voice's live pitch. Its 24-tap windowed sinc uses the actual previous samples and a copy of the decoder for the next samples. The copy follows the same loop predictor rules. A refill can change the next samples between calls.
- A gentle roll-off near the source limit keeps very low-rate noise effects from getting disproportionately loud. For voices up to 22.05 kHz a quiet band of **synthesized** harmonics comes from rectified differences evaluated at twice the playback rate. It fades in over the first 48 active ticks and fades out as pitch rises from 22.05 to 24.255 kHz. Full-rate sound and the disc's stereo input skip this treatment.
- A 64-tap converter takes the sum before 16-bit clipping to 48,000 Hz at the exact ratio 160/147. The peak guard reduces both channels together above 29,204 counts, leaving 1 dB of sample headroom. It does not guarantee an intersample ceiling. When nothing peaks the guard applies no gain. There is no volume normalization, separation of sources or model download.
- The converter and peak guard hold back 32 game ticks and 48 output frames, about 1.73 ms in total. A recording drains those samples once and contains exactly `ceil(ticks * 160 / 147)` stereo frames from reset. Rollback restores the filter history. Ordinary save files keep the original layout and restart the filters on load so either setting can open them.

[Mixer tests](../tests/test_mixer_hd.c) cover the last sample of tiny recordings, timing and pitch, block boundaries, both ADPCM loop rules, stereo overloads, rewind and quick states across settings. Coefficients are computed locally at initialization. Use the default path for portable reference digests.

## Voices for native code

A port that has replaced its sound library needs neither the ring nor the driver. [`kr_voice.h`](../runtime/include/kr/kr_voice.h) is what is left: 64 voices, each with a sample in sound memory, a pitch, a level, a side and a loop, and a function for each thing that a library asks its driver for. A voice knows where it is in virtual time whether anybody listens or not, and can be asked to say so once when it comes to a sample (`kr_voice_mark`, `kr_voice_come`). The mixer makes it heard. `kr_aica.c` turns the driver's requests into the same calls, so a recompiled library and a native one get the same voices.

`kr_voice_pitch_of` turns samples a second into an octave and a fraction as the AUDIO64 library does, rounding included, without the logarithm and the power it uses for that, whose last digits are not the same on every system. All 1,128,901 rates that the library takes were compared with it: 131 come out otherwise, by one step, from 176,400 a second on. `kr_voice_pitch_heard` changes the pitch for the ear alone. For the game the voice goes on as it did, so of several players online each can hear a sound as it comes to them. Levels and sides are never the game's to see. `kr_voice_view` and `kr_voice_edit` are for sound memory; the second mixes first what is due of it. The voices are a part of save states and of rewinding (`voices`). `tests/test_voice.c` checks them by themselves.

## Coverage and limits

`test_effect_start` in `tests/test_aica.c` starts an effect with the game's own requests and checks the position on the way, the event one cycle before and at the marker, the end, a restart while playing, loop points, and request `0x93`. The rest of `tests/test_aica.c` checks reset isolation, invalid offsets and spans, partial header rewrites, command order, wraparound, stereo synchronization, high channel masks, pitch changes, loop offsets, long time jumps, marker crossings, cancellation, wraparound and simultaneous responses. `tests/test_dev_dma.c` checks masking, pending state and source acknowledgement. `tools/test_runtime.py` runs it without game files.

`tests/test_mixer.c` checks the mixer by itself (each format, level, pan and send values, pitch and interpolation, loops, the ADPCM formula on hand-computed values, release, the clock, refusal of out-of-range requests, saturation, the disc input's levels, pans and clipping, and the ramp on values worked out by hand: up, down, a change in mid-ramp, each side of a pan by itself, a restart, and the limit of a tenth of a second), and `test_requests_reach_the_mixer` drives it through the ring. `tests/test_disc_audio.c` plays synthetic audio tracks through the drive commands and compares what reaches the mixer sample for sample: the join between two tracks, a pause and a resume, repeats, a stop, a missing file and a file of the wrong size. Each of four deliberate faults in the disc code (byte order, repeat count, offset within a track, no mix before a command) makes it fail.

Additional driver layouts remain open. Three things the driver does that the cursor model does not: `0xAD` can carry a pitch offset for that one play in bytes 6 and 7 (reported once if a game sends it, not applied; Demolition sends zero); a marker armed on a voice that has stopped fires at the driver's next poll, because its test is "the position did not pass it in order", where the model ignores such a request; and the driver keeps a table of playing flags that its header points at from `0xE0`, which Demolition's library never reads. DSP effects are not modelled; zero-init writes to AICA DSP microprogram RAM (`0x00703400`–`0x00703BFC`, performed by `acSystemInit`/`acSystemShutdown`) are silently accepted in `kr_dev.c`.

## AUDIO64 1.80c.2 and MANATEE.DRV (Mortal Kombat Gold)

Mortal Kombat Gold (US V1.006) switches dynamically between two ARM sound drivers during a run:

- **`AUDIO64.DRV` v1.80c.2** (20,732 bytes, SHA-256 `2c19fe6f…7f4d`) for boot and gameplay effects/CD-DA. Compared with 1.90h.2:
  - Its interface puts the response ring at `0x14A8` and channel positions at `0x14F0` (both publish `0x30040` at `0xEC`). On reset release `kr_aica.c` also clears the request ring (`0xB200`–`0xB3FF`) and doorbell (`0xB400`), matching the driver's startup drain when reloaded over dirty sound RAM left by `sdMemClear`'s `"SEGA"` fill (`0x41474553`).
  - Request `0x96` (`0x4720`) sets 4-bit direct send (`DISDL`, leaving `TL` at 0); `0x95` (`0x46D0`) writes DSP effect send only (unmodelled); `0xAD` (`0x4868`) sets `DISDL` from byte 3 and pan from byte 4 without reading byte 10; and `0x3E` (`0x3D00`) enables CD-DA direct sends at full level (`15, 15`, pans `0x0F, 0x1F`) rather than muted (`0, 0`).
- **`MANATEE.DRV` (1999.03.18)** (33,568 bytes = 32-byte `"SDRV"` header + 33,536-byte ARM binary, SHA-256 `12c461d7…5afc`) for CRI Sofdec movie audio (with `STREAM.MLT`):
  - Its header at `0xC4`–`0xD0` sets status block `0x13600`, doorbell `0x13400`, request ring `0x13200` and leaves `0xEC` zero. On reset release (`0x043C`, `0x0170`–`0x0184`), `kr_aica.c` zeroes `0x13000`–`0x17FFF`, sets `ram[0x13474] = 0xFF`, `*(0x13408) = 0x18000` and `*(0x00F8) = "SEGA"`.
  - A nonzero byte write to doorbell `0x13400` drains all 32 ring slots at `0x13200`, clearing byte 0 of each consumed slot and then clearing `0x13400` (`0x4948`–`0x498C`). Modeled PCM stream commands are `0x21` (start, reading `{addr, bytes}` from bank table `0x14180 + bank * 8`, `0x5560`/`0x79BC`), `0x22` (stop, `0x5638`), `0x25` (volume, `0x567C`/`0x6E14`), `0x26` (pan, `0x56B0`/`0x6E9C`) and `0x2E` (parameter reset, `0x5890`/`0x80E0`).
  - Sixteen 32-byte voice status structs sit at `0x13A00` (`0x13600 + 0x400`, 8 stereo ports left then right). Verified from `0x65D8`–`0x6684`: `+0x00` status (bit 0 playing), `+0x0C` loop count, `+0x14` total samples played (`loops * length + position`) and `+0x18` current sample index within the ring buffer (in samples). This corrects the earlier attribution of `0x13600` to AUDIO64 1.80c.2.
