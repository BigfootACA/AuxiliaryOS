# Filesystem write gates

A block-backed filesystem mounts read-only unless the caller requests writes
and the filesystem driver admits the mounted feature and recovery state. A
writable admission also requires a writable device and an exclusive
whole-device range claim. Unsupported or dirty state falls back to read-only
or rejects the mount; `force` never skips these checks.

Writes go to the selected block device. A private loop copy is an optional
disposable backing source. `statfs()` reports `ST_VOLATILE` when the mounted
source is such a private copy; changes to that copy are discarded when the
loop is detached or power is lost. Direct writes to ordinary writable block
media are durable according to that device's flush behavior and do not report
`ST_VOLATILE`.

The generic `volatile` mount option is accepted only when the source block
device is marked as a kernel-owned private copy. It describes that source's
lifetime and does not grant write access or bypass a filesystem gate.

For gated block filesystems, an RW-to-RO remount flushes the write session and
lets the driver persist its clean state before the exclusive claim becomes
shared. An RO-to-RW remount is not implemented; unmount and make a new
explicitly writable mount after the medium passes admission.
