# Web Installer entry points

The host opens a raw ADB `exec:` stream for auxfs, answers HELLO and sends
FILES. It then opens a separate `shell_v2` stream for the installer, which
waits for the read-only auxfs mount to become ready.

```text
exec:auxfs --mount /run/auxinstall/files
shell,v2,raw:auxinstall preflight --manifest AUXINSTALL1.manifest --json
```

`--mount` selects the fixed, read-only auxfs mount point. The device selects
the verification key from its trust store using the envelope key id.
The non-root auxfs command obtains a provider-stream relay from the root
auxinstall service over its `auxinstall.mount.v1` abstract Unix endpoint.
The service starts the root-owned auxfs child that owns `/dev/fuse`; the host
never receives that descriptor. The host keeps the auxfs stream open until the
The host keeps the auxfs stream open until the install service reports a
terminal result. A provider short read, EOF, timeout, disconnect, or other
transport failure makes the installation fail with `EIO` and may be retried
under the existing resume rules. An AEAD, cipher-digest, or hash-tree
validation failure returns `EBADMSG`; the service journals the failed
artifact, sends its dedicated attestation result, and does not retry or
resume that artifact.

The installer service is reached through the ADB `shell_v2` transport.  The
ADB destination starts with `shell,v2,raw:auxinstall`, followed by one of the
fixed commands below. The client builds it from the literal command grammar.

```text
auxinstall preflight [--manifest AUXINSTALL1.manifest] [--json]
auxinstall install   [--manifest AUXINSTALL1.manifest] [--json]
auxinstall status    [--json]
auxinstall resume    [--manifest AUXINSTALL1.manifest] [--json]
auxinstall abort     [--json]
```

`AUXINSTALL1.manifest` is an AUX provider file name.  The service rejects a
different name or a path containing a separator.  The manifest is opened with
the provider `OPEN` operation, so it can be supplied by auxfs or by the web
installer transport.  `preflight` verifies the signed plan and reports the
resources needed by `install`.  `resume` continues the durable transaction
identified by the manifest's install id.  `abort` records an aborted result.

The status endpoint is a localabstract stream named
`auxinstall.status.v1`.  It uses one UTF-8 JSON request per line and returns
one UTF-8 JSON response before closing the connection.  Version one supports
the following request.

The listener runs as root and checks `SO_PEERCRED` on every accepted socket.
It accepts uid 0, or the dedicated adb shell identity with uid and gid 2000;
all other peers are closed before a request is read.

```json
{"v":1,"op":"status","install_id":"00000000-0000-0000-0000-000000000000"}
```

The response carries the current state, the monotonically increasing event
sequence, and the terminal result when present.

```json
{"v":1,"ok":true,"install_id":"00000000-0000-0000-0000-000000000000","state":"downloading","event_seq":12,"result":null}
```

Malformed requests, unknown operations, and invalid install ids close the
connection with an error response.  Event details are defined by
`events.h` and the event schema document.

The root service also exposes `localabstract:auxinstall.control.v1`. The
endpoint accepts only uid 0 or the authenticated ADB shell uid/gid 2000. The
shell `auxinstall` command is a client of this endpoint and never opens the
journal, report key, or target device itself. A start request is:

```json
{"v":1,"op":"start","command":"install","manifest":"AUXINSTALL1.manifest"}
```

The service checks the signed manifest through `/etc/trust.d`, then streams
the normal event lines followed by a private control trailer carrying the
exit code. `status` and `report` return the durable journal view; `cancel`
records the terminal aborted result and never switches a slot. Malformed
requests and unauthorized peers are rejected before any manifest or device
access.

Every client is served by its own process, and a request line that does not
arrive within five seconds is dropped, so a stalled peer blocks nobody. Replies
are sent with `MSG_NOSIGNAL`; a client that leaves early never ends the service
or a worker. At most eight sessions run at once and the shell user (uid and gid
2000) may hold three of them, so an idle flood from the shell user cannot keep
root peers out. A client over its limit gets the busy reply at once.

Only one process at a time may change the transaction. `install`, `resume` and
`abort` first take a lock on `/var/lib/auxinstall/worker.lock` that the kernel
drops when that process ends. The lock does not depend on the service, so an
install the service lost track of by restarting still blocks a second one. While
it is held every such request is answered with `{"v":1,"ok":false,"error":16}`
and the busy exit code 8. `abort` first sends SIGTERM to the lock's owner, through
a pidfd and only while the lock still names that process, and waits up to five
seconds for it to end. `status` and `preflight` read the journal
without the lock and never repair it, so they cannot cut a record a worker is
still appending. `resume` keeps the slots recorded when the transaction began:
it refuses when the recorded target is the slot the board runs now. `install`
starts a new transaction, in a new journal, only when the last one is over;
while one is unfinished it fails with the transaction exit code 9.

## Install id representation

An install id is a UUID.  Text interfaces use the canonical lower-case form
with hyphens, for example
`00112233-4455-6677-8899-aabbccddeeff`.  Binary formats use the 16 UUID bytes
in network order, which is the canonical textual hex with hyphens removed.
Those exact 16 bytes are the AUXBIND1 `install_id` value, the HKDF-SHA-512
salt, and the `install_id` component of the CEK-wrap associated data.  No
ASCII UUID text is used as a cryptographic input.
