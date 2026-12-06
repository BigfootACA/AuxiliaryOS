# Guarded F2FS shrink

The guarded kernel entry points in `include/kernel/fs/f2fs-shrink-guard.h`
are for an offline, section-aligned shrink. The caller validates its GPT
plan, holds the storage lease, and supplies the userdata partition and its
zero-offset default-key view. Plan is read-only. Run reserves a backup and
journal before changing filesystem metadata. Lack of original free tail
segments returns `ENOBUFS` (`shrink.backup_space`).

The block layer checks the write range before forwarding either a regular
or a raw bio. The selected checkpoint supplies the free main-area bits,
inactive table copies and inactive checkpoint pack. SSA for a current
segment can also be written when closing its log: the selected checkpoint
already carries that segment's authoritative summary. Originally live
main-area blocks remain excluded across every pack change. The two
superblocks are enabled only after publishing the geometry checkpoint.
A metadata bio additionally needs the one-block permission granted by its
flushed intent. Reset is refused while the fence is active; the writer
does not issue discard.

## S7 journal v1

All integers are little endian. Addresses and lengths count 4096-byte
blocks from the start of the raw partition. CRC32C is calculated over
bytes 0 through 4091, using the standard initial and final complement.
The CRC32C itself is a u32 at offset 4092 in each page.

| Header offset | Field |
| ---: | --- |
| 0 | magic `F2FSJNL1`, 8 bytes |
| 8 | version u32 (1), fixed-header size u32 (160) |
| 16 | generation u64 |
| 24 | install ID, userdata PARTUUID and disk GUID, each 16 bytes (GUIDs in GPT byte order) |
| 72 | old and new block counts, each u64 |
| 88 | original raw primary superblock page SHA-256, 32 bytes |
| 120 | metadata block count, backup segment count, segment count per record copy, record limit and published record count; all u32 |
| 144 | original selected checkpoint version u64 and checkpoint CRC u32 |
| 156 | copy index u32 (0 or 1) |
| 160 | ascending u32 segment starts: backup list, copy A list, copy B list |

The first block of each copy is its header. Following blocks hold record
pages and spill onto that copy's remaining segments in listed order. The
two copies share the immutable ciphertext backup. Each record page starts
with magic `F2FSLOG1`, first record sequence u64, record count u32 and
four reserved bytes. It holds up to 84 records of 48 bytes: sequence u64,
target block u32, length u16, kind u16, SHA-256 (32 bytes). Sequences start
at 1. The kinds are backup chunk (1, 256 blocks), metadata intent (2, one
block), completion (3, one block), FS_VERIFIED for the shrunken filesystem
(4, raw primary block) and FS_VERIFIED for the restored filesystem (5, raw
primary block).

The backup stores the original `[0, main_blkaddr)` bytes in list order.
Its digest records precede every write intent. Headers are discoverable
only after backup readback passes. For an update, the writer flushes a
record page and publishes and flushes its matching header before updating
the other copy. The reader selects the highest valid generation and uses
its published record prefix. A copy with a damaged record page is invalid.

## Validation and rollback

The normal write order is intent, flush, keyed metadata write, flush,
raw readback, completion, flush. The raw Recover entry checks the identity
against the GPT partition and tail headers. It validates all backup hashes
and checks the whole current metadata interval before writing. A page must
match the backup or a completion for that address; only the last pending
intent permits an unrecognized page. A mismatch returns `ESTALE`. No valid
journal returns `ENOENT` for the caller to replan.

Recover converges the whole metadata interval to the backup: a page already
equal to its backup is neither written nor journaled, and the pending page
of an interrupted restore is completed first. A changed page needs at most
one intent and one completion across all attempts; a pending intent is
completed without another intent. Plan reserves one intent/completion pair
per metadata page, independent of how many times recovery is interrupted,
plus the two verification records. Originally live main-area pages have not
been written. An installer must stop using this rollback after Android takes
ownership of the shrunken filesystem.

Verify reopens the keyed view exclusively, checks both superblocks and
checkpoint packs, and scans the selected SIT and NAT with journal overrides.
Every live node and physical data block must have one matching summary and
cover every SIT bit. Compressed cluster headers and holes count toward the
checkpoint's valid-block total like fsck, without occupying SIT bits.
After Verify passes, the caller removes the mapping and clears its key
before marking FS_VERIFIED on the raw journal. Marking after a successful
Recover records the restored kind, separately from a completed shrink.
