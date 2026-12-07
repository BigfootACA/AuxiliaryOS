# Persistent kernel logs on logfs

Add `klog_persist=logfs` to opt in. The kernel looks for the exact GPT
partition name `logfs` and uses the existing vfat driver on a private block
volume. The FAT volume label is not used for discovery. If multiple matches
are present, the kernel skips persistence and warns once.

The default location is the root of the volume. For example,
`klog_persist=logfs,dir=/AUXOS/KLOG,quota=16M,keep=8` specifies a directory,
a total 16 MiB budget, and eight boot logs (including the current boot).
Missing directory components are created. The path must be absolute and
cannot contain empty components, `.`, or `..` (including within a name).
The default quota and retention are 16 MiB and eight boots.

Each boot creates a new `klog-0000000001.log` style file. Its ten decimal
digits are the largest existing sequence plus one. Its first line identifies
the kernel version, Git tip, boot timestamp, and persistence options. The
timestamp is the RTC time minus kernel uptime, or `unknown` without an RTC
that provides a usable time.
Only files matching that exact pattern count toward rotation. When space
under the configured quota is needed, the oldest of those files is removed
first. The filesystem's actual free space can limit writes sooner. FAT
short-name identity is checked again before rotation, so a replaced or
foreign entry is never removed. Foreign files can consume the volume;
persistence then stops with a warning and a drop count.

A kernel worker copies records from the log ring into batches and syncs
the batches to storage. If records are overwritten before the worker can
read them, the kernel reports the dropped record count. Normal shutdown
drains the ring up to a snapshot and syncs the volume. The panic path
does no FAT I/O. The private mount refuses dirty FAT volumes and inconsistent
FAT mirrors, so it does not run filesystem repair.

Detach stops new probes, waits for queued or running workers, then drains and
closes the private mount. It releases the disk pin even if the final flush
fails; `LastError` and `Dropped` retain the failure. The block observer queues
detach when removal hits the mounted volume's pin so removal can be retried.

Directory components use a private resolver and cannot cross the process
mount or alias tree. Panic notification disables the worker and probe before
the logger suppresses backend flushes.

The ipcbus object `/kernel/log/persist` exposes `Enabled`, `Filename`,
`WrittenBytes`, `Dropped`, `LastError`, `QuotaBytes`, `KeepBoots`,
and `Directory`.
