# FAT crash consistency

Writable FAT12/16/32 mounts use the Linux boot-sector dirty state and, for
FAT16/32, the FAT[1] clean bit. The volume is marked dirty and flushed before
any metadata or data write; a clean unmount clears both only after syncing
FSInfo (FAT32) and flushing the media. FAT12 images without an extended boot
signature remain read-only because they have no dirty marker.

A growing write selects free clusters without publishing them, writes the gap
and payload data first, then writes the FAT chain and finally the directory
entry. A shrinking truncate publishes the shorter size before zeroing the
tail and releasing clusters. A rename publishes the new directory entry
before removing the old one; an overwrite publishes the new source entry and
only then removes the victim. The new short entry temporarily carries the
reserved attribute bit 0x40 as a transaction marker. A zero-length move also
records its source directory slot in that marked entry, since no cluster chain
ties the two names together.

Metadata writes use the block layer writeback cache during normal operation.
`fsync()` and clean unmount drain that cache before publishing the next
metadata step; mount-time dirty recovery temporarily enables synchronous
metadata writes so validation and repair have a stable ordering. A device
with a volatile write cache must still honour the block flush issued by those
drains. The normal mount path does not force every FAT entry update directly
to the device.

On a dirty read-write mount, the driver first validates all referenced chains,
file sizes, directory parents and FAT12 split entries without writing. Only
after that pass succeeds does it reconcile split entries (12-bit entries
straddling a storage block) before treating the active FAT as authoritative
and repairing the other copies. Split entries are published low
byte first: when the active copy differs from a mirror only in that first
byte, recovery rolls the active entry back to the mirror value; otherwise it
keeps the completed active entry and repairs the mirrors. A single-FAT FAT12
volume cannot recover a torn publication without a mirror, so it mounts
read-only. The driver then repairs the remaining FAT copies and runs recovery
in three passes. The first pass walks the directory tree with an explicit heap
stack and records each entry, including zero-length owners, as a compact name
hash plus directory and slot indices, deferring zero-length cleanup. The second
pass resolves conflicts: duplicate short names defer a
marked entry when an unmarked owner exists; duplicate cluster chains keep the
marked entry; a marked long name removes unmarked duplicates when the names
match; and a zero-length transaction entry removes its recorded unmarked
source. Surviving transaction markers are cleared, and a zero-length marker
restores the entry's zero start and size. The third pass rolls forward: it trims
chains longer than the published file size, repairs a torn last entry in a
directory chain by writing end-of-chain, repairs the `..` entry of moved
directories, removes orphaned LFN slot groups, reclaims clusters that no
retained directory entry references, and recounts free space. A same-name
marker whose short alias collides with an unmarked owner is rolled back by
dropping the marker, so a case-only rename or same-alias overwrite keeps the
old owner. When the short aliases differ, the marked long name rolls forward
and the unmarked duplicate is removed. The commit point is removal of the
old source entry (and the victim for a replacement); a crash before that
point may roll back the marked destination. The volume remains dirty while it
is mounted and is marked clean only after a successful clean unmount. A
failed media write
stops further writes, poisons the mount so `fsync` reports the error, logs
the first transition to read-only/failed state (and an unmount of that
volume), and leaves the volume dirty for recovery.

Recovery does not rewrite FSInfo. It recounts free space in memory and
publishes that count only when the filesystem is synced or cleanly unmounted.

The `norecovery` mount option refuses a writable mount of a dirty volume with
`EUCLEAN` before anything is written, so that nothing is repaired unasked. A
read-only mount is not affected.

This gives the following recovery contract:

- After AuxOS mounts and cleanly unmounts a dirty volume, `fsck.fat -n` must
  report no structural errors.
- Without the AuxOS recovery mount, `fsck.fat -n` may report dirtiness or
  mirror divergence, and `fsck.fat -a` may only perform benign
  repairs (synchronising FAT copies and reclaiming unreferenced clusters).
  Data and directory entries whose `fsync()` completed before the power cut
  must remain present.
- Recovery is bounded to 128 nested directory levels and a node limit that
  scales with the volume (directory slots in its data clusters plus the
  FAT12/16 root entries, with a floor of 65536); a dirty volume beyond
  either limit is refused with `EIO`, logs the reason, and is left dirty
  rather than overrunning kernel memory or the stack.
- A raw `fsck.fat -n` run before the AuxOS recovery mount may report
  `FATs differ`, lost clusters, or duplicate references. That is the expected
  pre-recovery state of a two-FAT volume interrupted between updates.

The Windows ESP mount integration is owned by the Windows installer:
`windows-install` commits `e399fe5040` and `527d2b44d2` provide the private
root-owned mode-0700 parent check, FAT classification, and statfs-gated write
path. The FAT driver only supplies the root-only `0600/0700` handle modes and
does not duplicate that mount workflow.
