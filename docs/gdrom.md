# GD-ROM command ownership

[The boot ROM interface](https://mc.pp.se/dc/syscalls.html) uses group 0 at the GD-ROM vector. The guest submits a command with function 0 and checks a request ID with function 1. A completed request returns 2 and a subsequent check returns 0. The toolkit implements this in [kr_disc.c](../runtime/src/kr_disc.c).

## Observed failure

In the US V1.001 test build a file read stored its request ID and entered the pending state at `0x8C029340`–`0x8C02936A`. A subcode poll at `0x8C02A7A8` submitted command 34 before the guest had collected command 17. Accepting that second command let the guest overwrite its only handle at `0x8C02A7EC`. In a 45-billion-cycle trace the first stream DMA was submitted as ID 2714 and never checked. The subcode poll took ID 2715.

The runtime now retains one result until it is collected or explicitly discarded. The read still copies data synchronously. While a result is outstanding, another submission returns **zero** without running the second command, writing its output buffer or advancing the request ID. This follows the tested caller's no-request path at `0x8C02A810`. The linked reference describes negative errors for a failed submission. Zero for this busy case is a compatibility choice based on the observed caller. Its generality across BIOS versions remains unverified.

## State transitions

- A successful submission allocates a nonzero ID. A command failure also has a result to collect.
- Server polling does not consume the result. Checking a different ID leaves it untouched.
- The matching check returns the result once, copying four status words when a buffer is supplied. A matching abort, initialization or reset frees the slot.
- The sector address in a read is the logical block address plus 150. Type 1 GETSCD returns a placeholder of 14 zero bytes. The tested host needs completion. CD audio position, drive delays and general asynchronous transfers still need work.

Set `KR_LOG_GDROM=1` to trace submissions, declined commands and reads. [The disc-free suite](../tests/test_gdrom_getscd.c) exercises contention, repeated checks, wrong IDs, failure, abort and reset. [The startup checks](https://github.com/CodaLilitari/demolition-dc-recomp/blob/main/docs/startup.md) cover the interaction with [audio events](aica.md).
