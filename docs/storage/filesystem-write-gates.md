# Filesystem write gates

A block-backed filesystem mounts read-only unless the caller requests writes
and the filesystem driver admits the mounted feature and recovery state. A
writable admission also requires a writable device and an exclusive
whole-device range claim. Unsupported or dirty state falls back to read-only
or rejects the mount; `force` never skips these checks.

For gated block filesystems, write consent is explicit: callers pass `rw` in
the mount option data. Omitting `rw` mounts the filesystem read-only, even when
the volume is clean. `ro` or `MS_RDONLY` keeps it read-only. The mount manager
and eSysMgr preserve `rw` in mount data for FAT, F2FS and ext.

Option order follows Linux: a later `ro` clears an earlier `rw`, and a later
`rw` restores it. `defaults` does not grant write consent for a gated type; the
toolbox, mount manager and eSysMgr warn when it therefore remains read-only.

`storaged` is an exception to the caller consent rule: it mounts removable,
writable media with `rw` unless its caller passes `ro`. It adds `norecovery`
to that consent, so a dirty FAT volume is not repaired unasked. If the mount
fails with `EROFS`, `EUCLEAN` or `EIO`, it tries once more read-only, without
`rw` and `norecovery`. A caller that passes `rw` itself gets the normal gate:
a dirty FAT volume is repaired, and a refused write is returned as an error.

Ext volumes with an internal journal are admitted when the driver can replay
and write it; see [ext4](../filesystems/ext4.md). An explicit `rw` request
that cannot be honoured fails with `EROFS` and a warning naming the reason.
An eSysMgr unit that explicitly requested `rw` fails closed on `EROFS` or
`EUCLEAN`; it never retries that unit as a read-only mount. A unit without
explicit `rw` follows the normal gate and may mount read-only.

Writes go to the selected block device. A private loop copy is an optional
disposable backing source. `statfs()` reports `ST_VOLATILE` when the mounted
source is such a private copy; changes to that copy are discarded when the
loop is detached or power is lost. Direct writes to ordinary writable block
media are durable according to that device's flush behavior and do not report
`ST_VOLATILE`.

AuxiliaryOS exposes `ST_VOLATILE` as the statfs flag bit `0x4000`. It marks a
filesystem backed by disposable private media; it does not describe ordinary
block media or imply that writes were denied.

File-backed loop devices currently do not forward `flush` to the backing file.
Their durability follows the loop driver's flush behavior until propagation is
implemented.

The generic `volatile` mount option is accepted only when the source block
device is marked as a kernel-owned private copy. It describes that source's
lifetime and does not grant write access or bypass a filesystem gate.

For gated block filesystems, an RW-to-RO remount flushes the write session and
lets the driver persist its clean state before the exclusive claim becomes
shared. An RO-to-RW remount is not implemented; unmount and make a new
explicitly writable mount after the medium passes admission.

EFI SimpleFileSystem OpenVolume is an intentional exception to the caller
consent rule: a non-VM EFI volume requests `rw` so firmware applications can
use the normal writable file contract. If the filesystem gate refuses that
request with `EROFS` (for example FAT12 or a casefold ext4 volume), the
provider logs a warning and reopens the same volume read-only. Other errors
are returned to the EFI application.
