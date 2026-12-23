# FAT crash consistency

Writable FAT12/16/32 mounts use the Linux boot-sector dirty state and, for
FAT16/32, the FAT[1] clean bit. The volume is marked dirty and flushed before
any metadata or data write; a clean unmount clears both only after syncing
FSInfo (FAT32) and flushing the media. A volume without an extended boot
signature has no boot-sector marker; FAT12 then has none at all, stays
writable, and is never recovered automatically.

The write gate still keeps FAT12 read-only: a mount which asks for `rw` fails
with `EROFS`. Only the self-tests, which mount below the gate, write FAT12.

Mounting a clean volume writes those markers and nothing else. A read-only
mount writes nothing, dirty or not.

## Order of writes

Metadata goes through the block layer writeback cache. A flush writes the
reserved area and the allocation tables first and the directories and data
after them, so an operation which needs the opposite order flushes in between:

- A growing write fills clusters nobody refers to, then links them, then
  publishes the size. A power cut leaves a chain longer than the file.
- A truncation makes the shorter size durable before it touches the table.
  Removing a file does the same with its directory entry.
- A growing directory makes the new cluster durable before the link to it.
- A rename makes the new entry durable first. It carries the reserved
  attribute bit 0x40 as a marker while the old names remain. The `..` entry
  of a moved directory follows, then the victim and the source are removed
  and flushed, and the marker goes with the next writeback.

An exchange of two names (`RENAME_EXCHANGE`) rewrites two entries in place and
has no marker. A power cut between the two leaves both names on one chain;
that volume is mounted read-only and nothing on it is lost.

## Recovery

A writable mount of a dirty volume first reads the whole directory tree and
every chain, and plans all repairs before it writes anything. The plan may

- finish or undo an interrupted rename,
- cut a file chain back to the published size,
- remove long name slots without an owner and the start of empty files,
- free clusters which nothing refers to, and
- copy the active allocation table over the other ones.

Anything else is not repaired by guessing: a chain shorter than its file or
ending in a broken entry, a cluster with two owners, a `..` entry which names
the wrong parent without a rename to explain it, more than 128 nested
directories, or more entries than the volume could hold (at least 65536). Such
a volume is left exactly as it was and mounted read-only, with a warning which
gives the reason. `fsck.fat` can then repair it.

A marked entry is dropped when the rename has removed nothing yet: its victim
is there beside the source, or the entry lost its long name. Otherwise it is
kept, and what is left of the source and the victim is removed. An empty file
has no chain which ties its two names together. After a power cut before the
removal it is dropped if there was a victim, and otherwise both names stay.

A FAT12 entry may straddle two sectors. If the first table does not fit the
volume, the second one is tried, and used only if everything fits it.

The repairs are written in an order in which every intermediate state can be
planned again: parent links, removed entries, chains and orphans, markers,
table copies. A power cut or an I/O error during recovery therefore only means
that the next writable mount starts it again.

Recovery does not rewrite FSInfo. It recounts free space in memory and
publishes that count only when the filesystem is synced or cleanly unmounted.

The `norecovery` mount option refuses a writable mount of a dirty volume with
`EUCLEAN` before anything is written, so that nothing is repaired unasked. A
read-only mount is not affected.

## Errors

A failed metadata writeback stays pending, and the next `fsync()` or unmount
tries it again. A data sector which cannot be read fails that read alone. A
failed data write, or a table which makes no sense, stops all writes: the
mount turns read-only, `fsync()` reports the error, and the volume stays dirty
for the next recovery.

A directory whose chain is broken lists the entries which are left and then
reports `EIO`. Entries beyond 65536 are not read.

## Contract

- After AuxOS recovers and cleanly unmounts a volume, `fsck.fat -n` must
  report no structural errors.
- Without the AuxOS recovery mount, `fsck.fat -n` may report dirtiness, lost
  clusters, or that the tables differ. During a rename it may also report
  duplicate references.
- Data and directory entries whose `fsync()` completed before the power cut
  must remain present.

The Windows ESP mount integration is owned by the Windows installer:
`windows-install` commits `e399fe5040` and `527d2b44d2` provide the private
root-owned mode-0700 parent check, FAT classification, and statfs-gated write
path. The FAT driver only supplies the root-only `0600/0700` handle modes and
does not duplicate that mount workflow.
