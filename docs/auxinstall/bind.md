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
The entire record is at most 592 bytes.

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
| 10 | Rollback index | u64 BE positive monotonic index |

The signer and verifier require the persistent expiry sentinel. Stage1
does not consult the RTC for persistent records. For ram-installer,
stage1 rejects when RTC time reaches the expiry or is unavailable or
earlier than 2020-01-01 00:00:00 UTC. Stage1 runs offline and the user
can adjust its RTC. The expiry check raises the cost of using an old
installer record and does not establish trusted time.

For persistent records, the shared floor record is stored at
`/auxos_meta/auxinstall/version-floor` (`AUX_INSTALL_BIND_META_PATH`). Each
floor source has one of three states: a validated value, absent by design, or
a read or validation failure. A failure rejects verification. When both the
metadata floor and the signed slot-manifest sequence are valid, stage1 uses
the greater value; it may use one valid source when the other is absent by
design. Absence must never stand for an unavailable or unreadable source. A
first install is identified by an explicitly provisioned, valid `AUXFLOOR`
record whose value is zero. With no valid source, verification fails closed.
The signed rollback index must be at least the selected floor; equality is
allowed for a resumed or already installed image. This state is ordinary
durable filesystem metadata and is not written to RPMB.

Ram-installer records do not consult either persistent floor source. They still
require a positive rollback index and enforce their expiry time, so a new device
can boot a time-limited installer before persistent metadata exists.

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
