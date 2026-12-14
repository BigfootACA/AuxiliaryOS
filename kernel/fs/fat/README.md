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
reserved attribute bit 0x40 as a transaction marker.

On a dirty read-write mount, the driver treats FAT copy 1 as authoritative,
repairs the other FAT copies, resolves duplicate references in favour of a
marked rename entry, removes unmarked duplicates, clears published
zero-length chains, trims chains longer than the published file size, repairs
the `..` entry of retained moved directories, removes orphaned LFN slot
groups, reclaims clusters that no directory entry references, recounts free
space, and refreshes FSInfo. A same-name marker with an unmarked victim is
treated as an aborted overwrite and the victim is retained. The volume
remains dirty while it is mounted and is marked clean only after a successful
clean unmount. A failed media write stops further writes, poisons the mount
so `fsync` reports the error, and leaves the volume dirty for recovery.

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
- A raw `fsck.fat -n` run before the AuxOS recovery mount may report
  `FATs differ`, lost clusters, or duplicate references. That is the expected
  pre-recovery state of a two-FAT volume interrupted between updates.

The Windows ESP mount integration is owned by the Windows installer:
`windows-install` commits `e399fe5040` and `527d2b44d2` provide the private
root-owned mode-0700 parent check, FAT classification, and statfs-gated write
path. The FAT driver only supplies the root-only `0600/0700` handle modes and
does not duplicate that mount workflow.
