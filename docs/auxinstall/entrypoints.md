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
The host keeps the auxfs stream open until the
install service reports a terminal result.  A provider EOF or timeout makes
the installation fail with `EIO`.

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

## Install id representation

An install id is a UUID.  Text interfaces use the canonical lower-case form
with hyphens, for example
`00112233-4455-6677-8899-aabbccddeeff`.  Binary formats use the 16 UUID bytes
in network order, which is the canonical textual hex with hyphens removed.
Those exact 16 bytes are the AUXBIND1 `install_id` value, the HKDF-SHA-512
salt, and the `install_id` component of the CEK-wrap associated data.  No
ASCII UUID text is used as a cryptographic input.
