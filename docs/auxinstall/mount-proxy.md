# AUXINSTALL mount proxy v1

The non-root `auxfs` command is only a provider-stream relay. It asks the
root installer service over the abstract Unix stream socket
`localabstract:auxinstall.mount.v1`; the service starts its own root-owned
`auxfs` child and relays only the AUXP byte stream. The FUSE listener itself
accepts only uid 0 after checking `SO_PEERCRED`, so the host-controlled ADB
shell never receives a `/dev/fuse` descriptor. The CEK-wrap and stage2 keys
are passed to that child only, from root-owned files the shell cannot read.
The manifest has no plaintext digest for a chunked artifact, so the root
service copies it on the strength of the per-chunk AEAD checks of the root
auxfs child, the only server of the mount. When the service copies a plain
artifact it checks each chunk against the manifest hash tree or digests again.

## Request

The client sends exactly one UTF-8 line:

```json
{"v":1,"op":"mount"}
```

The line includes its terminating LF. Unknown fields, extra lines, a missing
LF, or any operation other than `mount` are rejected with `EINVAL`.

## Reply

For a successful request the service mounts one FUSE instance at
`/run/auxinstall/files` and sends this line with one `SCM_RIGHTS` control
message containing the already opened `/dev/fuse` fd:

```json
{"v":1,"ok":true,"mountpoint":"/run/auxinstall/files","flags":"ro,nosuid,nodev,noexec"}
```

The service owns the original fd and the mount. The root auxfs child owns the
received descriptor and must set `FD_CLOEXEC`; the ADB relay never receives a
descriptor. The mount uses `allow_other` together with
`default_permissions`; this permits the root installer to read the mount
while the daemon's inode permissions restrict reads to root.
The kernel FUSE data uses `rootmode=40000` (the octal `S_IFDIR` value),
`user_id` and `group_id` from the accepted peer credentials, and
`default_permissions`. The mount syscall also applies `MS_RDONLY`,
`MS_NOSUID`, `MS_NODEV`, and `MS_NOEXEC`.

An unsuccessful request receives one JSON line and no descriptor:

```json
{"v":1,"ok":false,"error":16}
```

`error` is a positive Linux errno. `EINVAL` means a malformed or unsupported
request, `EACCES` means an unauthorized peer, `EBUSY` means another mount
lease is active, `ENODEV` means `/dev/fuse` is unavailable, `EPERM` means the
fixed mount was refused, and `EIO` means setup or cleanup failed. An
unauthorized peer may instead be closed before its request is read.

The success JSON and descriptor are one `sendmsg()` reply for the root-only
FUSE lease. The receiver must use `recvmsg()` and reject a success line
without exactly one descriptor, an error line with any descriptor, or a
message with truncated ancillary data. The ADB relay reply has no descriptor;
it only acknowledges that the service-side child is ready.

## Lifetime

The accepted connection is the mount lease. The service accepts only one
active lease and one mounted `/run/auxinstall/files`. It keeps the connection
open after the successful reply and watches it for EOF, hangup, or error. The
root child closes its descriptor and socket when auxfs exits; the service then
closes its copy and calls `umount2("/run/auxinstall/files", MNT_DETACH)`.
The same cleanup runs when the service detects a failed auxfs process or a
failed setup. A second request while the lease is active returns `EBUSY` and
does not open or mount another FUSE device.

The ADB relay holds the only relay slot while it runs. It watches the root
child through a pidfd: when the child exits for any reason, for example a
manifest below the version floor, the relay passes on what the child had
already written, waits at most two seconds for the client to take it, closes
the client connection and ends, so the next request is accepted. When the
client closes first, even while both directions are full because the child
has stopped reading, the relay stops the child with SIGTERM and, after two
seconds, SIGKILL. A relay whose child lives is not cut off by an idle timer:
the open mount is the lease.
