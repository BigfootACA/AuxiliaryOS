# F2FS tail shrink and block evacuation

## Scope

The caller supplies the new number of main-area sections for an offline
F2FS volume. The volume keeps its start address. The caller keeps the old
mapping until both F2FS superblocks and the checkpoint are durable. Shrink
uses the mapping's ordinary reads, writes and flushes.

The planner calculates the new end from the main-area start, sections,
segments per section and 512 blocks per segment. An exclusive mount
validates the existing metadata layout and clean checkpoint. The planner
keeps the SIT, NAT and SSA locations and preserves the reserved and
overprovisioned segment counts.

## Evacuation

The old main area is divided into sections. For every section at or beyond the
new main-area end, R2 reads its SIT entry and summary entries. Each valid
block is resolved through its summary, NAT entry, node footer, and parent
address. This makes a stale summary or a concurrent change fail closed.

Data and node blocks are relocated through the P2a writer transaction. The
transaction allocates a destination below the new exclusive main-area limit,
writes the block, updates the parent address or NAT entry, and stages the old
block invalidation in SIT. SSA summaries, SIT and NAT changes, and checkpoint
journals are emitted by the same transaction. Shrink rotates any current log
in the excluded tail. Each transaction stages at most one tail segment and
its associated nodes. Until its checkpoint commits, the selected checkpoint
still refers to the original blocks and selected SIT and NAT copies. The
transaction only writes SSA for logs that the preceding checkpoint reads
from its own summaries or for previously free segments.

Encrypted file data is copied through the raw block view as ciphertext. The
inode number and logical page stay unchanged, so the FBE v2 file IV remains
unchanged and R2 never asks for a CE file key. Metadata and casefold directory
blocks use the ordinary view; raw relocation preserves the bytes at the new
DUN without decrypting or re-encrypting them. Encrypted names are ordinary
encrypted node data and follow the raw path as well.

FBE data relocation uses an explicit raw block view. The block contract marks
these reads and writes `BIO_CRYPT_RAW_VIEW`; a default-key target forwards
them to its lower device without applying the metadata key. Metadata and
non-FBE blocks remain on the ordinary default-key view and therefore follow
the destination DUN.

## Checkpoint and superblock recovery

The operation has two durable phases.

1. Evacuation alternates checkpoint packs. The writer flushes copied data and
   then writes the new nodes, inactive table pages and checkpoint body. It
   flushes those blocks before writing and flushing the checkpoint footer.
   A cut before the footer leaves the previous pack selected.
2. After the tail is empty, the geometry checkpoint records the smaller
   user block and free segment counts. Its redo record occupies the first
   unused block after the checkpoint pack, within the same segment. This
   checkpoint clears the NAT bits flag. The redo record stores the new full
   superblock, a fingerprint of the old copy, and the version and CRC of the
   checkpoint header. Its own CRC covers the entire record. The writer flushes
   the record before publishing the footer, then writes and flushes the
   secondary superblock followed by the primary.

Recovery selects the newest complete checkpoint and verifies both copies of
its header. If its counts still describe the old geometry, the old
superblocks remain valid and a caller can retry the shrink. If its counts
describe the new geometry and the superblocks lag behind, recovery verifies
the associated redo record and writes whichever superblock copies still
need repair. This is safe to repeat across another cut. The record lies
outside the pack's advertised length and needs no clearing. A later
checkpoint's version makes it obsolete.

## Interface and validation

`f2fs_shrink()` holds an exclusive claim across recovery, evacuation and
geometry publication. A zero section count only recovers the last checkpoint.
The returned block count is valid on success and may be used to shorten the
mapping. Partition edits and their journal belong to the caller.
This operation changes persistent media. Callers must run it only as part of
an explicitly user-authorized offline maintenance operation; the ordinary
filesystem mount write gate does not grant authorization to shrink a volume.
The caller also supplies the root-reserved block count used by the target
mount policy. Before moving data, the planner checks the final checkpoint and
redo record, rejects active orphans, and proves that free segments cover all
tail evacuation and forced log rotations.

## QEMU crash matrix

The host fixture is made with `mkfs.f2fs` and contains a plain file, a file
large enough to place blocks in the tail, an fscrypt directory with a test
key, and a casefold directory. Its guest disk adds a default-key layer model
that distinguishes raw FBE ciphertext from metadata view writes. The host
records hashes before the operation.
After a normal shrink, host `fsck.f2fs --dry-run` must report a clean image and
all hashes must match. The guest pauses after each write or flush, one cut
per copy of the fixture. The host kills QEMU at the pause marker. On reboot,
recovery reports the old or new geometry. The host validates that geometry
with `fsck.f2fs`, checks every file hash and verifies casefold lookup. The host
also compares the encrypted block bytes at the original and relocated
addresses. Only the host uses the file key.
