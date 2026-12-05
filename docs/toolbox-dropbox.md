# toolbox dropbox report store

## Scope

`dropbox` stores bounded indexes for bugreport, tombstone, and ANR report
files. Production stores live under `/data/auxiliaryos` on the platform's
existing writable ext4 `/data` contract; the service rejects a missing,
read-only, or non-ext4 `/data` mount with `EAGAIN`. Test images may use
`/var/log` only with an explicit selftest switch. Each
report file is mode 0600 and is copied into the store. The first line of each
report is an index record. Kernel submissions carry kernel-validated uid and
sequence values; root CLI and service submissions receive the root uid and a
store-local sequence:

```
type=bugreport sequence=1 uid=0 size=10 name=report-1000.txt
```

The mode-0600 `index` file holds an optional `limit=N` line. The default
limit is 16 reports, the maximum is 64, each report is limited to 32 MiB,
and the total payload budget is 256 MiB. Source data is
read from one already-open descriptor and copies require complete writes.
Source basenames must not contain ASCII whitespace. Each add flushes and
closes the staged report before publishing its final filename. After a
writer exits, the next store operation reclaims its unfinished report and
any abandoned limit update under the store lock.

## Access

- Only real root (real and effective uid 0) may add, list, read, delete, or
  change the limit. Non-root callers receive `EACCES`.
- A non-root report owner still cannot read reports directly. Kernel-stamped
  sender access is limited to the root `dropbox --service` consumer.
- A report reader writes the copy to the requested path or to `FILE.copy`
  in the current directory when the path is omitted, and prints the resulting path.
- Directory and report names are checked before use; symlinks are refused by
  `O_NOFOLLOW`, and report files are created with `O_EXCL`. Export directories
  must be root-owned and private against rename by other users. Root-owned
  sticky directories are also supported.
- The store directory is root-owned mode 0700. Report and index files are
  root-owned mode 0600, so unprivileged toolbox processes cannot inspect or
  mutate the store.
- `dropbox --service` is the privileged kernel sender. The service starts
  from `user/esysmgr/units/dropbox.yaml` with an always-restart policy, after
  the `dropbox-storage-ready` gate. `confd` publishes `/system/storage` /
  `State=ready` only after the existing `/data` contract is a writable ext4
  mount. The service also retries until the platform has mounted persistent
  `/data`, opens both report
  directories, calls `/kernel/dropbox/StorageReady`, waits for its `Ready`
  event, and then consumes tombstone events until stopped. On restart it
  reattaches the same mount and replays tombstones not already indexed.
  It never accepts owner or sequence values from a caller. Bugreport and ANR
  producers use a root-only submit policy; non-root senders have no submit
  permission.
- Startup and IPCBUS loss replay scan the pinned kernel directory in kernel
  sequence order. The store records the cursor and count of policy drops.
  The cursor and the stored kernel tombstones are reset when the kernel
  BootId changes or the scan finds no surviving tombstones, because kernel
  sequences are only comparable within one kernel epoch. Tombstones still in
  the kernel directory are imported again after the reset; stored copies
  whose kernel files are gone are discarded. Root reports are kept. A
  policy drop, including an invalid or unreadable kernel tombstone, is
  terminal and counted, so a replay always converges. Live callbacks continue
  after replay, including when an entry could not be read.
  Bugreport and ANR reports use the synchronous Submit method, so the caller
  sees a refused report instead of a silent loss.
  Each submit takes the store lock for its publication. A graceful stop calls
  `/kernel/dropbox/StorageRelease`; an owner bus disappearing releases the pin
  automatically, so remount and service restart can bind a new directory.

## Rotation

All five operations take an exclusive `flock` on the same root-owned
mode-0600 `.lock` file inside the pinned store. The file stays in place
between operations. Closing the descriptor releases the lock. The kernel
also closes it on process exit, including `SIGKILL`, so another caller can
proceed automatically. Contending callers retry for up to about ten seconds.

Admission reserves up to four slots and one quarter of the byte limit for
root reports. Each kernel UID can fill one quarter of the count and byte
limits, with a count share of at least one. Under pressure a new record can
replace its owner's oldest eligible record or reclaim unused capacity held
by an owner above its share. If the record cannot fit, the store keeps its
existing files. Kernel tombstone and report sequences are ordered separately.
With a count limit of four or less every slot is reserved for root reports,
so kernel tombstones are only admitted in place of the same UID's older one.

Read, delete, and list validate files against their headers and enforce a
lowered count limit by removing the oldest records in sequence order,
kernel tombstones first. Invalid, duplicate, symlinked, or foreign directory
entries are ignored.

## Kernel submit channel

Kernel crash producers publish a root-owned file descriptor and a kernel
stamped record on `/kernel/dropbox/Events`. The record contains `type`, `uid`,
`sequence`, `name`, `credential=kernel`, and a named `file` descriptor. The
`Ready` channel is emitted only after the root-only `StorageReady` method has
accepted a non-tmpfs directory FD. The method pins that directory in the
kernel, so crash workers and the service use the same persistent mount across
mount namespaces and reboots; no worker opens the early tmpfs path.

The service also owns `/system/dropbox/Submit`, mode 0600. A root diagnostic
producer sends `type`, `name`, `credential=service`, and a root-owned
descriptor; the service supplies uid and sequence and holds the store lock
only for that one transaction. Bugreport and ANR producers can use this same
method without stopping the management CLI.

Export staging names have the exact form
`.dropbox-export-<16 hex digits>.pending` (40 characters plus NUL). Cleanup
also recognizes the pre-suffix 16-hex form, skips the requested target leaf,
and unlinks only a root-owned mode-0600 regular file whose inode still matches
the opened descriptor.
