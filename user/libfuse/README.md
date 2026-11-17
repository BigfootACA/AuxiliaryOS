# Native FUSE subset

The kernel uses Linux FUSE protocol 7.31 over `/dev/fuse` (major 10,
minor 229). The shared client also serves virtio-fs. INIT negotiates the
daemon's minor version, with a minimum of 7.9. No writeback-cache, splice,
locking, xattr, or device-cloning features are advertised. The kernel accepts
Linux INVAL_ENTRY and INVAL_INODE notifications to expire cached names and
attributes; the native library does not yet provide notification helpers.
Mounting starts an independent INIT request. Client signals and rejected
access attempts do not cancel connection initialization. Negotiated page
limits apply to each read, write and directory request.

`libfuse3.so` provides the high-level `fuse_main`/`fuse_new` interface and
low-level sessions, request callbacks, replies, directory encoders and
basic option parsing. Include `<fuse3/fuse.h>` or
`<fuse3/fuse_lowlevel.h>` and link with `-lfuse3`. This is a source API
subset; the native headers do not promise libfuse's full binary ABI.
Event loops run in the foreground with one request-processing thread.
Use esysmgr for service lifetime management.
The library consumes `attr_timeout`, `entry_timeout`, `kernel_cache`,
`direct_io` and `use_ino` options, and separates mount flags such as `ro`
from FUSE kernel data. Unsupported options return an error.

Examples:

```
mkdir /tmp/hello
fuse-hello -f /tmp/hello
```

From another shell, read `/tmp/hello/hello`, then `umount /tmp/hello`.
`fuse-passthrough /tmp/source /tmp/target -f` exports an existing backing
directory. Mounting requires the ordinary mount privilege. The
`fusermount3` is a ktools applet. It supports unmount and mounting with an
explicitly inherited `fd=N`; it does not implement the privileged libfuse
socket handshake or install a setuid executable, and requires the ordinary
mount privilege.

Supported kernel mount data: `fd`, `rootmode` (octal), `user_id`,
`group_id`, `allow_other`, `default_permissions`, `max_read`.
Both `fuse` and `fuse.SUBTYPE` mount types select the client. FUSE
connection state and control are exposed by native IPCBus objects under
`/kernel/fs/fuse/<id>`, including the `Abort` method. Closing the daemon's last
device description also aborts the connection and wakes all waiters.
Without `allow_other`, real, effective and saved user and group IDs must
all match the mount owner. Without `default_permissions`, ordinary opens
use daemon permissions, while execution still requires inode execute bits
and `access(2)` uses the daemon's ACCESS callback. Once a request has been
delivered, interruption retains its result until the daemon replies or the
connection aborts. FLUSH survives fatal signals and can request INTERRUPT;
RELEASE runs in the background on local connections.

Names are looked up each time because the VFS has no dentry cache.
Attribute timeouts apply within each open handle. The existing private
file-mapping path reads pages through the same FUSE client. Read-only shared
mappings are accepted; shared writes and writable mprotect upgrades are
rejected because writeback mappings are not implemented.

Run `ktest --only fuse` for daemon and POSIX tests, and boot with
`driver_selftest=fuse` for framing and disconnect tests. Both are part
of `utils/run-tests.sh`.
`utils/test-fuse.py`, run on the build host through `aux-slot` with `O`
set, additionally builds the unmodified libfuse 3.16.2 hello example and
exercises a real virtiofsd backend. Its archives, RAM file and logs stay
under `O`.
