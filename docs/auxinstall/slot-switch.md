# Qualcomm slot switching

This document specifies the W-D Qualcomm UFS implementation. The selected
scheme is S: AuxiliaryOS synchronizes the shared firmware, commits Qualcomm
GPT slot attributes, and then selects the UFS boot LUN with the UFS query
`WRITE ATTRIBUTE` request. Scheme R is retained as a read-only comparison.

The implementation is a QEMU and review target. The first physical run is a
dry-run performed by Claude. No code path in this worktree writes a physical
device during inspection of the image.

## Qualcomm attributes

The slot fields are Qualcomm GPT attributes, not the AOSP misc priority
format. Only these bits are managed on `boot_a` and `boot_b`:

| Bits | Meaning | Range |
| --- | --- | --- |
| 48-49 | priority | 0-3 |
| 50 | active | 0 or 1 |
| 51-53 | retry count | 0-7 |
| 54 | successful | 0 or 1 |
| 55 | unbootable | 0 or 1 |

The default state is one active slot with active=1, priority=3,
successful=1, retry=0, and unbootable=0. The other slot has active=0,
priority=2, successful=1, retry=0, and unbootable=0. A one-shot switch sets
the target to active=1, priority=3, retry=7, successful=1, unbootable=0 and
the other slot to active=0, priority=2, successful=1, retry=0,
unbootable=0. A newly written slot is active=0, priority=0, retry=0,
successful=0, and unbootable=1 until its contents have been verified. After
verification it is active only when selected, priority=3 for a new default or
2 otherwise, retry=7, successful=0, and unbootable=0. Its first successful
boot sets successful=1.

Every state transition requires exactly one active slot. The active slot must
have priority greater than zero, unbootable=0, and either successful=1 or
retry greater than zero. The old Android slot remains a valid fallback during
the whole transaction. No operation may leave both slots active. GPT reads
load and validate the protective MBR, both GPT headers, both entry arrays, and
all CRCs. GPT writes preserve every non-managed attribute bit, every other
entry, and every other partition.

## Firmware ownership and policy

Firmware synchronization is AuxiliaryOS-only. On every AuxiliaryOS boot,
`slot-check` runs before the AuxiliaryOS bootctrl service marks the boot
successful. If the firmware in the Android current slot differs from the
AuxiliaryOS slot, AuxiliaryOS runs the journaled, readback-verified
synchronization transaction below. The Android root module never writes a
firmware partition; it may only read the slot manifest and request an allowed
one-shot switch or return.

The fixed allowlist is processed in this order, with both `_a` and `_b`
suffixes:

`xbl`, `xbl_config`, `abl`, `tz`, `hyp`, `devcfg`, `qupfw`, `qupv3fw`, `aop`,
`aop_config`, `cpucp`, `imagefv`, `shrm`, `uefi`, `multiimgoem`, `dsp`,
`cmnlib`, `cmnlib64`.

For each entry, AuxiliaryOS hashes source and target. Equal hashes skip the
copy. Otherwise it copies the exact partition bytes, calls `fsync()`, and
hashes the target again. A journal cursor advances only after readback
matches. A missing item, size mismatch, failed readback, or unknown required
firmware stops preflight and leaves the old Android slot selected.

The following are excluded from the copy allowlist: `boot`, `init_boot`,
`vendor_boot`, `dtbo`, AuxiliaryOS `vbmeta`, `vbmeta_system`, `recovery`, and
`super`. The deny list includes `modem_x`, `modemst1`, `modemst2`, `fsg`,
`persist`, all RPMB-related data, `keymaster_x`, `keystore`, and other TEE or
key material. These partitions remain in their existing device state. If the
boot chain requires one of them to match the other slot, preflight reports the
dependency and requires a separate user decision; it never silently copies
the partition. Firmware versions and rollback indexes are recorded for
anti-rollback review. A hash match does not bypass a loader anti-rollback
check.

## `slot-check` format

`slot-check --json` emits one JSON object. All fields below are required;
unknown fields are ignored by readers only when their type is valid. When
`auxos_meta` is unavailable, `install_id` and `default_boot` are `null` and
`reference_manifest` is `"none"`; the image fields then describe the full
partition range because no actual image length is available.

```json
{
  "version": 1,
  "install_id": "00000000-0000-4000-8000-000000000001",
  "default_boot": "a",
  "current_slot": "b",
  "hash_algorithm": "sha256",
  "partitions": [
    {"name":"boot","image_bytes":9,
     "image_sha256":"97ce193f90dd823eefd16f4d698e23f4ee22401e93c45d1bfabec088f8b4d8af",
     "partition_bytes":16,
     "partition_sha256":"72fc9786af8a15146c61a20b0c6021baeb306c94cc2f068cb1f89a5ca736e33e"},
    {"name":"init_boot","image_bytes":14,
     "image_sha256":"99835f92ad8b48992edc39e9e0469818df54d5224bfa2b834594b21d25da7fc7",
     "partition_bytes":16,
     "partition_sha256":"5e781e33d80891afc707b17d4c2b1f784054793be02a8ebfc5d84825a21e8432"},
    {"name":"vendor_boot","image_bytes":16,
     "image_sha256":"305fd863870d54c693adb4b726167be77d050bde0490f5bfe2f44420d95fb178",
     "partition_bytes":16,
     "partition_sha256":"305fd863870d54c693adb4b726167be77d050bde0490f5bfe2f44420d95fb178"},
    {"name":"dtbo","image_bytes":9,
     "image_sha256":"1981edabef8cc456406afeec8904282b280b453afab98ec648bc7b198e4aa3d5",
     "partition_bytes":16,
     "partition_sha256":"41d2ff014bdfe7cac181e25f72be2551d53c03976b6aa14a276cff3f04977fec"},
    {"name":"vbmeta","image_bytes":11,
     "image_sha256":"ffba56e2b15e84185f2d19cf836a050dd064f2b6055306ef9af3f5274c748b6d",
     "partition_bytes":16,
     "partition_sha256":"d75ade2e65f1e932dd0e6961e661cdea4237515b44c5051dad037c7892f81f88"}
  ],
  "excluded": ["modem_x","modemst1","modemst2","fsg","persist",
               "keymaster_x","keystore","rpmb"]
}
```

The schema version is the integer `1`. `install_id` is the UUID assigned by
the install transaction. `default_boot` and `current_slot` are one-character
values `a` or `b`. The partition list has exactly these five names and this
order: `boot`, `init_boot`, `vendor_boot`, `dtbo`, `vbmeta`. `image_bytes` is
the actual image payload length and `image_sha256` is its 64 lowercase
hexadecimal SHA-256. `partition_bytes` is the exact GPT partition length and
`partition_sha256` is the 64 lowercase hexadecimal SHA-256 of exactly that
many bytes after zero padding. Sparse-image holes and filesystem
normalization are never used. The exclusion list reports the
fixed deny policy; it does not authorize writes to any listed item. The
complete policy also excludes `vbmeta_system`, `recovery`, `super`, all
TEE/key material, and all RPMB data.

The host bundle contains only the actual-length image files. Its signed
`AUXINSTALL1` item maps `plain_size` to `image_bytes` and carries
`image_sha256`, `partition_bytes`, and `partition_sha256` in that order.
AuxiliaryOS validates all four values before the first target write, checks
`partition_bytes` against the target GPT entry, and passes the actual payload
to the zero-tail writer. The writer zero-fills the remainder, calls `fsync()`,
reads back exactly `partition_bytes`, and compares `partition_sha256`.
Installation accepts a row only when all four values match; GPT attributes and
boot-LUN changes happen later in the transaction. After the verified commit,
the device writes the same rows to
`/auxos_meta/auxinstall/slot-manifest.json`.
`slot-check` performs the same image and full-length partition comparisons
before bootctrl marks AuxiliaryOS successful. An artifact without a direct
partition target has `partition_bytes=0` and an empty `partition_sha256`.

The following vectors use a 16-byte fixture partition. The input bytes are the
literal UTF-8 strings shown, without a trailing newline; the writer appends
zeroes to 16 bytes before hashing. `vendor_boot_b` is already 16 bytes and
therefore demonstrates the no-padding case.

| Partition | Image bytes | Image SHA-256 | Partition bytes | Partition SHA-256 |
| --- | ---: | --- | ---: | --- |
| `boot_b` | 9 | `97ce193f90dd823eefd16f4d698e23f4ee22401e93c45d1bfabec088f8b4d8af` | 16 | `72fc9786af8a15146c61a20b0c6021baeb306c94cc2f068cb1f89a5ca736e33e` |
| `init_boot_b` | 14 | `99835f92ad8b48992edc39e9e0469818df54d5224bfa2b834594b21d25da7fc7` | 16 | `5e781e33d80891afc707b17d4c2b1f784054793be02a8ebfc5d84825a21e8432` |
| `vendor_boot_b` | 16 | `305fd863870d54c693adb4b726167be77d050bde0490f5bfe2f44420d95fb178` | 16 | `305fd863870d54c693adb4b726167be77d050bde0490f5bfe2f44420d95fb178` |
| `dtbo_b` | 9 | `1981edabef8cc456406afeec8904282b280b453afab98ec648bc7b198e4aa3d5` | 16 | `41d2ff014bdfe7cac181e25f72be2551d53c03976b6aa14a276cff3f04977fec` |
| `vbmeta_b` | 11 | `ffba56e2b15e84185f2d19cf836a050dd064f2b6055306ef9af3f5274c748b6d` | 16 | `d75ade2e65f1e932dd0e6961e661cdea4237515b44c5051dad037c7892f81f88` |

Firmware synchronization uses the same full-entry rule. These short fixture
payloads are retained as source labels; an actual firmware row uses the GPT
entry length rather than the string length:

| Partition | Fixture payload | Fixture payload SHA-256 |
| --- | --- | --- |
| `xbl_a` | `xbl-a-v1` | `75929153d533d967372b6fefbd5265e83e86e0fd41610fd81fc34b5867b7cd59` |
| `xbl_b` | `xbl-b-v1` | `1baacc9b17d93eab3a33853247847609c5156f01ba780c34b1ea4e939e33eb4e` |

## Default storage and `auxos_meta`

The shared `slot-manifest.json`, default-boot value, completion record, and
rollback floor are stored under `/auxos_meta/auxinstall/` in a new GPT
partition named `auxos_meta`. The floor is the shared
`/auxos_meta/auxinstall/version-floor` record named by
`AUX_INSTALL_BIND_META_PATH`. They are never stored in Android
`/metadata`, whose encrypted metadata keys must remain untouched, and they
are never stored in `misc`. Files use a unique temporary file opened with
`openat(O_EXCL)`, complete `write()` calls, file `fsync()`, `renameat()`, and
directory `fsync()` before the new value is accepted. The shared `AUXFLOOR`
decoder rejects a wrong magic, size, digest, or rollback value. Completion is
an `AUXCOMP1` 112-byte record containing the slot, generation, install id,
manifest version and manifest digest; its own SHA-256 covers the preceding
fields. Missing or malformed completion, default-boot, manifest, or floor
data fails closed.

GPT creation is not part of this batch. A later installer batch must create
`auxos_meta` only when a wipe or userdata shrink has created space. The
partition is 4 MiB, with a 1 MiB-aligned start and size, placed after
`userdata` and before any other newly-created partition. Its GPT name is
exactly `auxos_meta`; its custom type GUID is
`79d566d7-2ee7-4eeb-b3f8-3c6f404417a0`, defined in
`include/auxinstall/partition.h`. Only LUN0 may be changed; no GPT on another
LUN is modified.

At boot, the `auxos-meta` mount unit selects
`/dev/block/by-name/auxos_meta`, which is published only for the selected boot
disk. The unit waits for that path through block add events without polling.
Before it mounts the filesystem, the service verifies the custom GPT type,
the boot disk parent, and the non-removable device flag. A removable disk with
the same partition label cannot become metadata or receive a zero floor.

The root `auxinstall` status service starts even when the metadata partition
is absent. Provisioning then makes no writes, logs the unavailable floor
through logd, and leaves the status endpoint available. Preflight rejects the
missing floor. Manifest loading attempts provisioning again, so a partition
mounted after service startup can be initialized on the next preflight without
a periodic retry. After the partition has been created and mounted, the service
creates a zero-valued
`version-floor` only when `/auxos_meta/auxinstall` is empty and has no
initialization marker. It writes the floor with `O_EXCL`, syncs it, then
durably writes `version-floor.initialized`. A valid existing floor is kept
unchanged and gains a marker if needed. If the floor is missing after the
marker exists, or the floor is damaged, the service fails closed instead of
resetting it. The later installer batch owns partition creation.

For AuxiliaryOS-only installation where `userdata` remains at disk end,
`auxos_meta` is not created. The root module then supports one-shot switch,
return, and full integrity checks, and reports `reference_manifest: none`.
It does not invent a fallback location. The install planner must also reserve
the partition before creating any later new partition.

The measured target layout provides the reason for the conditional creation:
LUN0 is 251456913408 bytes with 4 KiB blocks; `userdata` starts at
24462917632 and is 226993975296 bytes. Its end leaves 20480 bytes, exactly
the backup GPT, so there is no free space for a 4 MiB partition without a
wipe or shrink.

The AOSP evidence available in the read-only source tree defines misc bytes
0-2048 as `bootloader_message`, bytes 2048-16384 as vendor bootloader space
(including an optional A/B message at 2048-4096), and bytes 16384-65536 as
the wipe package. That layout is unrelated to Qualcomm GPT attributes. No
reliable read-only dump establishes current vendor-space occupancy on the
target, so the occupancy question remains recorded as pending. No misc write
is permitted before that evidence exists, and the settled implementation
does not write misc at all.

## Transaction and interruption behavior

The backend stores two fixed-size 64-byte `AUXSLOT1` journal records in the
installation service's durable journal. Each record carries generation,
source and target slots, stage, firmware cursor, old and new attributes, old
and target boot-LUN values, a state binding tag, and CRC-32C. The next record
is written, its file is `fsync()`ed, and it is read back and selected before
the transaction advances. Non-dry-run callers must provide both durable
journal write and read hooks. On restart the newest valid copy is selected;
a torn newest copy falls back to the older valid record. Resume reconstructs
from this record and never relies on process memory.

Each allowlisted firmware item also has a durable 256-byte `AUXFW1` record
after the two phase records. It binds the ordered firmware index, source and
target slots, type GUIDs, unique GUIDs, and both LBA ranges. The record is
written and `fsync()`ed before its payload copy and contains the source hash,
target-before hash, and target-after hash. Resume rejects a changed identity,
source hash, target-before/after state, or torn record with `EUCLEAN`; a
dry-run never creates or repairs these records. A new transaction clears all
old `AUXFW1` records before its durable zero-cursor `JOURNAL` record; resume
with a nonzero firmware cursor retains the records for that transaction.

Resume compares the complete GPT and `bBootLunEn` with both recorded old and
new states. A `GPT_COMMIT` record is durable before the first of the four GPT
sector writes; its copy selection follows the committed backup-first write
order if both CRC-valid copies diverge. Old GPT plus old LUN resumes pending
work, new GPT plus old LUN resumes at the boot-LUN step, and new GPT plus new
LUN completes the journal.
Any CRC-valid mixed state is reported as `EUCLEAN`; it is never guessed or
overwritten.

The required write order is:

| Step | Stable state and interruption handling |
| --- | --- |
| 1. Dry-run | Read complete GPT, `bBootLunEn`, both slot firmware hashes, and print every GPT, firmware, and UFS write. Do not write any device or journal. |
| 2. Journal | Re-read GPT and LUN, reject a stale plan, then write the initial journal. Failure leaves the Android slot unchanged. |
| 3. Firmware | Copy one allowlisted pair, `fsync()`, read back, and advance the journal. Interruption leaves GPT/LUN unchanged; resume repeats only the incomplete item. |
| 4. Verify | Record that every allowlisted pair passed. Failure leaves GPT/LUN unchanged; the copied target remains inactive or unbootable. |
| 5. GPT | Change only the managed bits on the two boot entries and commit both GPT copies. Read back the complete GPT and CRCs. On failure restore old attributes and verify them. |
| 6. LUN | Read old `bBootLunEn`, write only 1 or 2, and read back. On failure restore old GPT and old LUN, then verify both. |
| 7. Complete | Write and verify the final journal record. If only this record is lost, resume observes new GPT plus new LUN and completes the journal. |

At every failure before verified LUN selection, the original Android GPT
attributes and boot LUN remain or are restored. A failed restore is reported
as `EUCLEAN` and requires recovery tooling; the implementation never assumes
that a partially selected slot is safe. If a power loss leaves exactly one
GPT copy valid, `gpt_load_recover()` rebuilds the other entry array and
header from that copy, fsyncs it, and validates both copies before returning.
When both copies are individually valid but divergent, the durable journal
stage selects the write-order copy through `gpt_load_recover_prefer()`;
without that selection, divergent copies fail closed. Two invalid copies also
fail closed and require recovery tooling. GPT redundancy is written and
validated before the UFS
query write. The old Android slot remains priority 2,
successful, active=0, and unbootable=0 under the committed target state.

The production `write-image` command defaults to the same dry-run gate. A
RAM inspection image rejects `--execute`; a persistent image requires the
explicit flag and a signed four-field slot manifest. Every persistent
`bootctrl --execute` path requires the caller's effective `CAP_SYS_BOOT`; root
without that capability is rejected. No build-time switch or filesystem
marker authorizes slot writes. `bootctrl stage-verified a|b --execute` is the
production writer for `aux_slot_plan_new_install()`: it leaves the target
inactive and unbootable before the first payload write.

The production `bootctrl activate-verified a|b --execute` path consumes only
a target that was staged unbootable and has passed payload verification. It
uses the same journaled GPT plus UFS transaction and keeps the Android slot
bootable until the final verified activation. `bootctrl boot-failed
--execute` is the production retry-decrement and fallback path when a trial
slot fails before completion.

The Qualcomm driver implements UFS `READ ATTRIBUTE` and `WRITE ATTRIBUTE` for
only `bBootLunEn`. It rejects every other IDN, index, selector, and write
value. The block object exposes only `UfsBootLunRead` and `UfsBootLunWrite`,
and a write performs read-before, query write, and read-after under the host
lock. Production bootctrl selects this path from the block topology and
requires UFS boot-LUN enabled, boot-LUN range, and write-protection state to
be known and writable; a missing or inconsistent topology is `ENOTSUP` or
`EPERM`, never a GPT-only fallback. Non-UFS or non-Qualcomm disks return
`ENOTSUP`.

## Boot completion and one-shot return

The service final activation uses the `aux_slot_activate_verified()` contract
in [slot-activation.md](slot-activation.md). It supplies the install id,
manifest digest, and all five verified partition rows; the library owns the
GPT/UFS backend and durable activation identity.

The target system marks successful first. Only after `markBootSuccessful`
finishes does it restore the stored default slot. The Android root module does
this at `boot_completed`, then calls `bootctl set-active-boot-slot`; the
AuxiliaryOS bootctrl service performs the equivalent operation after its
`slot-check`. While OTA or Virtual A/B `update_engine` merge is in progress,
both systems reject a switch or return request. No boot-completed write is
automatically enabled in a RAM inspection image: `AUX_IMAGE_KIND` defaults to
`ram-installer`, and only an explicit `AUX_IMAGE_KIND=persistent` build
enables automatic completion.

## Scheme R comparison

Scheme R would write AuxiliaryOS content into the current Android slot's
`recovery_x` and ask ABL to boot it with a `boot-recovery` BCB message. It
avoids changing UFS boot-LUN state, but it depends on ABL BCB support and on
the exact `recovery_x` capacity. Those facts are not established by the
available read-only evidence. It overwrites stock recovery, must repeat the
write after every OTA, and leaves recovery and OTA rollback behavior to
vendor-specific code. It is therefore not used.

Scheme S requires a UFS query write attribute path. The existing driver had
query reads and no general userspace query writer; this change adds the
restricted `bBootLunEn` read/write path and fixture coverage. A GPT write can
leave redundant copies needing repair, a failed firmware readback leaves an
inactive target, and a failed LUN write is rolled back to the old GPT/LUN.
An unproven loader, anti-rollback rejection, or failed rollback can still
require signed recovery. EDL may recover the device only when its signed
loader, programmer, and authorization accept the operation; this tree does
not assume EDL availability or invoke it.

## Validation

The QEMU `auxslot` fixture covers each conversion, every transaction stage,
GPT/LUN rollback, journal tearing, resume, managed-bit preservation, and
dry-run no-write behavior. The UFS protocol fixture covers valid and invalid
attribute requests and readback. Physical hardware is not used by these
tests.
