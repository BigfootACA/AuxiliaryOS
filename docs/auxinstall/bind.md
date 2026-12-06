# AUXBIND1 v1

The boot ramdisk contains two files at fixed paths.

| Path | Contents |
| --- | --- |
| `/auxinstall/AUXBIND1` | Plaintext binding record followed by its Ed25519 signature |
| `/auxinstall/stage2.sealed` | Stage2 nonce, ciphertext and tag in AUXSEAL1 format |

The record starts with the eight ASCII bytes `AUXBIND1`, followed by
each TLV below in ascending type order, and ends with the raw 64-byte
Ed25519 signature. The signature covers the magic and every TLV byte.
Each TLV is `u16 BE type ‖ u16 BE value length ‖ value`, with no padding.
Every field appears exactly once and no additional TLVs are accepted.
The entire record is at most 576 bytes.

| Type | Field | Value bytes |
| ---: | --- | --- |
| 1 | Version | u16 BE, value 1 |
| 2 | Key id | Eight raw bytes |
| 3 | Board serial | 1–255 UTF-8 bytes, no NUL, compared byte for byte |
| 4 | Install id | 16 UUID bytes in canonical network order |
| 5 | Release id | 1–128 ASCII bytes with the AUXINSTALL1 identifier syntax |
| 6 | Expires | u64 BE. Session expiry as Unix seconds for ram-installer. Exactly `0xffffffffffffffff` for persistent |
| 7 | Stage2 SHA-256 | 32 bytes, covering the complete stage2.sealed file |
| 8 | Image kind | u8, 1 = ram-installer, 2 = persistent |
| 9 | Stage2 artifact id | 16 raw bytes, used in stage2 seal associated data |

The signer and verifier require the persistent expiry sentinel. Stage1
does not consult the RTC for persistent records. For ram-installer,
stage1 rejects when RTC time reaches the expiry or is unavailable or
earlier than 2020-01-01 00:00:00 UTC. Stage1 runs offline and the user
can adjust its RTC. The expiry check raises the cost of using an old
installer record and does not establish trusted time.

One installation can have both a ram-installer record and a persistent
record with the same install id, stage2.sealed bytes and stage2 artifact id.

The current tree has no stage1 consumer for this record. Image production
therefore records the binding for a future boot verifier but does not claim
that the kernel or bootloader enforces its signature, serial, expiry, seal,
or image-kind fields. Until that consumer exists, these checks are outside
the AuxiliaryOS boot path.

## Per-installation report key

The backend generates a fresh random 32-byte report key for each
installation and puts the raw bytes at `/etc/auxinstall/report.key`
inside sealed stage2. The file belongs to `root:root` and has mode 0400.
Only the root installer service reads it. The ADB shell user and WASM
modules must have no access to the file or its contents. The service
uses it for the attest event and keeps it out of events and the journal.

[Report attestation format](events.md#report-attestation)
