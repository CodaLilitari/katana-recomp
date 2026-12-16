# GD-ROM commands and CD audio timing

[The boot ROM interface](https://mc.pp.se/dc/syscalls.html) uses group 0 at the GD-ROM vector. The guest submits a command with function 0 and checks a request ID with function 1. A completed request returns 2 and a subsequent check returns 0. The toolkit implements this in [kr_disc.c](../runtime/src/kr_disc.c).

## Observed failure

In the US V1.001 test build a file read stored its request ID and entered the pending state at `0x8C029340`–`0x8C02936A`. A subcode poll at `0x8C02A7A8` submitted command 34 before the guest had collected command 17. Accepting that second command let the guest overwrite its only handle at `0x8C02A7EC`. In a 45-billion-cycle trace the first stream DMA was submitted as ID 2714 and never checked. The subcode poll took ID 2715.

The runtime now retains one result until it is collected or explicitly discarded. The read still copies data synchronously. While a result is outstanding, another submission returns **zero** without running the second command, writing its output buffer or advancing the request ID. This follows the tested caller's no-request path at `0x8C02A810`. The linked reference describes negative errors for a failed submission. Zero for this busy case is a compatibility choice based on the observed caller. Its generality across BIOS versions remains unverified.

## State transitions

- A successful submission allocates a nonzero ID. A command failure also has a result to collect.
- Server polling does not consume the result. Checking a different ID leaves it untouched.
- The matching check returns the result once, copying four status words when a buffer is supplied. A matching abort, initialization or reset frees the slot.
- The sector address in a read is the logical block address plus 150. Drive delays and general asynchronous transfers remain unmodeled.

Set `KR_LOG_GDROM=1` to trace submissions, declined commands and reads. [The disc-free suite](../tests/test_gdrom_getscd.c) exercises contention, repeated checks, wrong IDs, failure, abort and reset. [The startup checks](https://github.com/CodaLilitari/OpenDemolition/blob/main/docs/startup.md) cover the interaction with [audio events](aica.md).

## Track clock

Command 20 starts the inclusive range of audio tracks supplied by the guest. A request must stay in one density area and name contiguous tracks in the mounted map. Gaps, data tracks and invalid repeat counts fail without restarting the previous track. The runtime treats 0 as one pass, 1 through 14 as additional passes and 15 (or `0xFFFFFFFF` / `-1`, as passed by Shinobi `gdFsDaPlay` in Mortal Kombat Gold) as indefinite. The [command list](https://kos-docs.dreamcast.wiki/group__gdrom__syscalls.html) and [track and subcode fields](https://kos-docs.dreamcast.wiki/syscalls_8h_source.html) give the interface. Finite repeat semantics and treatment of pregaps need comparison with a physical drive.

Elapsed virtual CPU cycles determine the position at [75 frames per second](https://www.13thmonkey.org/documentation/SCSI/mmc5r04.pdf#page=98). Polling never advances the clock. Command 22 freezes the elapsed cycle count, including fractions of a sector. Command 23 resumes a paused track. A new valid play request replaces the old one. Stop, seek, initialization and reset clear the transport. Aborting a request discards the result only.

The same clock positions the samples. When the [mixer](aica.md#the-mixer) is on and the track's file is there, `kr_disc.c` hands it the next samples of the playing range, across track joins and repeats, and stops at a pause exactly where the clock stops. The game never sees samples, only the states below, so a run is the same with and without the files.

| State | Drive function 4 | Command 34, selector 1, byte 1 |
| --- | ---: | ---: |
| Cleared | 1 | 0 |
| Playing | 3 | `0x11` |
| Paused | 1 | `0x12` |
| Finished | 1 | `0x13` |

The drive returns its previous idle value of 1 outside active playback. Only the audio state is modeled in the 14-byte response. The other bytes are zero. Command 40 (`CMD_GETVER`) writes the 28-byte version string `"GDC Version 1.00 1998-09-25"` (NUL-terminated) to `params[0]`; reporting 1.00 matches the status-only `CMD_GETSCD` model (Shinobi `gdFsInit` enables GDC ≥ 1.01 Q-channel track/FAD polling when the parsed version is `>= 0x00010001`). Track, index and time fields and play by sector (21) remain open. The [transport tests](../tests/test_disc_audio.c) check both polling interfaces at exact boundaries, including a one-sector track, pause across a fractional sector, `repeat = 0xFFFFFFFF` and command 40.

## Mounting a track map

Use the [track exporter](chd.md) to prepare the directory. Each row gives a track number from 1 to 99, `data` or `audio`, starting LBA, positive sector count and either `trackNN.iso` for a data file or `-` for an omitted file. Track numbers must increase. Extents must be ordered, nonoverlapping, fit in the 24-bit frame address space including lead-out, and stay on one side of LBA 45000. Blank lines and comments starting with `#` are allowed.

Mounting validates the map and opens every named file before replacing the old disc. Failure leaves the previous disc, pending result and track clock intact. A successful remount closes old files and clears pending results and playback. A successful open alone does not validate sector contents. Use input hashes or a strict export for that.
