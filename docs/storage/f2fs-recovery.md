# F2FS roll-forward recovery

Writable mounts scan the warm-node fsync chain after checkpoint and geometry
validation. They replay nodes for each fsynced inode through its last FSYNC
mark, then checkpoint the recovered data, inode metadata and dentries. Orphan
inodes are removed in the same recovery transaction.

The recovery planner estimates required user blocks before starting writes.
`NEW_ADDR` remains an F2FS reserved block with no physical data allocation;
reads from such a slot return zeroes. Encrypted file data is relocated as raw
bytes, without requiring a file key.

If planning or replay returns `ENOSPC`, `ENOTSUP` or `EUCLEAN`, the exclusive
writable probe is discarded. The driver logs the inode, block, stage, error
and estimated allocation size, then retries with a read-only mount of the
checkpoint as found on disk. The read-only view does not replay the fsync
chain or remove orphans. An explicit `ro` mount always uses that view. Other
I/O errors fail the mount.

Recovery replaces an existing dentry in chain order. An empty directory victim
is removed with its parent link count adjusted. A non-empty directory victim
is unsupported and causes the read-only fallback. In unencrypted parent
directories, recovered dentry names containing NUL or slash bytes are
rejected; encrypted parent directories recover raw ciphertext names verbatim.

The focused `f2fs-recovery` test group uses `mkfs.f2fs`, `sload.f2fs`, QEMU and
`fsck.f2fs`. The runner skips the group when the host is not arm64 or a required
tool is missing.
