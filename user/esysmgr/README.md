# Early services

Boot starts `core`, waits for `kernel-boot`, then starts `base`, `system`,
`network`, `daemon` and `user`. Configuration and logging services join the
first group with `wanted-by: [core]`. Core membership is required and ordered:
all members must finish starting before core is ready. Use a readiness
notification for a service whose configuration endpoint must be available
before probing. Core services may use kifs, /run, /dev, /proc, /sys and the
boot serial console; they must not require an initramfs, unprobed hardware,
or later groups.

After core starts, PID 1 calls `/kernel/boot` method `CoreReady`. Other PIDs
receive `EPERM`. The kernel waits for this handshake before unpacking the
optional initramfs and probing devices. After 30 seconds without CoreReady
the kernel warns and continues device probing in degraded mode.
`init.core_timeout_ms=1..30000` can shorten this deadline.
`init.core_wait=0` disables early userspace and the handshake. A custom
`rdinit=` retains late startup unless `init.core_wait=1` explicitly opts in;
the executable's path never determines handshake support. Kernel/self-test
boots retain late startup and do not need the handshake.

`kernel-boot` watches the read-only `/kernel/boot` property `State`. Its
values are `starting`, `probing` and `completed`. `Timestamp` is the
monotonic time in milliseconds of that transition; both properties change
atomically. Completion means the initial probe and deferred retries have
settled, including post-probe initialization. Devices with missing suppliers
can remain deferred. Test boots finish kernel self tests before userspace.

The gate subscribes before reading the current value, so completion before
esysmgr starts is handled too. It waits indefinitely. Its default 30 second
starting timeout only logs one warning; it never releases the gate. Change
the warning delay with `/etc/esysmgr/units/kernel-boot.yaml`:

```yaml
name: kernel-boot
type: gate
requires: [core]
timeout: 60
gate: {path: /kernel/boot, property: State, value: completed}
```

Other `gate` units can watch a string property in the same way. `timeout`
uses the usual unit syntax; `infinity` disables the warning. Dependents
should declare `requires: [NAME]`. A missing property or a lost publisher
keeps them waiting; a replacement publisher can still satisfy the watch.

Unit loading installs every bus policy before committing any units. A policy
failure discards the entire pending load, including units without bus names,
even at boot when invalid unit files may otherwise be skipped. This fails
closed: no service starts with an unprotected bus namespace. Boot enters the
emergency shell; a failed reload keeps the previously loaded units.

The `bus-own`, `bus-activate` and `bus-prefix` prefixes of a service admit the
account its start action runs as, and the members of that action's group.
`bus-prefix` only installs that rule: a call there neither starts the service
nor waits for it, and the path is not reserved. Like `bus-own` it needs the
trusted service role. `service.bus-group`
names another group for the prefixes alone, for a service whose own group is
also held by others, such as applications. A group that does not resolve leaves
the prefixes to root and is logged; the action's group is not used instead.

Foreground and daemon services may opt in to connection leases with
`service.lease-idle`, a duration in seconds, and a `bus-own` entry naming an
`/apps/<package>` path. Each client
first publishes a lifetime method on its own IPCBUS connection and calls
`/system/esysmgr` `WatchLeaseClient` with `{path, member, ownerEpoch}` for that
method and its connection ID. It then calls `AcquireLease` with the service
`{path}` and keeps the returned `lease` integer. The call completes once the
service is running, or fails if startup fails. `ReleaseLease` takes `{path,
lease}` on the same connection. `ReleaseLeases {}` releases every lease owned
by that connection, including one whose reply was lost. Disconnecting the
connection also releases all of its leases. Failed or canceled acquisitions
release their watch; a watch with no lease or bound service expires after ten
seconds. Register a new watch before acquiring again. A removed watch no longer
sends `ClientDeath` when the connection closes. A UID may hold at most 32
leases per service. Each non-root UID may hold at most two client watches;
the non-root watch pool holds 12 clients total, leaving four of the 16 global
slots for root. Per service, 224 non-root leases leave 32 of the 256 global
leases for root. `AcquireLease` checks permissions for the named service:
root and callers with the `service` role are allowed by default. Other
non-root roles, including `accessibility`, `manager` and `admin`, need an
explicit `service.lease-allow` rule. Root remains authorized regardless of
role. A service may add callers under `service.lease-allow`, with `uids`,
`groups` and `capabilities` lists. `WatchLeaseClient` allows root, the
`service` role, or a caller authorized for at least one loaded lease-managed
service. `/system/esysmgr` `List` remains public and returns unit names, types,
statuses, results, descriptions and wanted state. When the
last lease goes away, a service started by a lease stops after the configured
idle time, once every active `requires` unit has stopped. A dependency started
by a lease is also reclaimed after its own idle time. An explicit root start
or restart keeps it running; a socket or bus activation does not take it over.
An acquisition while it is stopping waits for a replacement to start.
Services without `lease-idle` retain their existing lifecycle. A service that
must publish its endpoint before clients proceed should use `startup-pipe` for
readiness.

For example, a test service can allow one UID in addition to root and system
roles:

```yaml
service:
  lease-idle: 5
  lease-allow:
    uids: [1001]
```

The lists may instead name groups or effective capabilities. Entries are
additive; they do not remove the root and system-role defaults.

Product programs, libraries and base configuration are linked into the
kernel under `/kifs/bin`, `/kifs/lib` and `/kifs/etc`. Writable root directories
contain links preserving `/usr/bin`, `/usr/lib`, `/bin`, `/lib` and `/etc`.
A root login on the console, over ssh or through `adb root` opens a full root
shell: user and group id 0, every capability and the admin role, which no role
gate refuses. Giving up the root ids, `no_new_privs` and SECBIT_NOROOT end the role.
A task is made admin only by a request for its next exec that a process made which
holds the admin role or the admin grant of a service, as `getty` and the sshd
worker do for the shell they start: an exec of its own, a setuid one included,
never makes a task admin, and a shell that is not root never has it.
`/proc/PID/status` shows `AuxRole` and `AuxGrant`, whether the task holds the
admin grant (`admin` or `none`); any process that may read the status file sees
who holds one, so the grant is no secret. `getty` hands
the role over inside the login it runs itself; with `-l` it executes the login
program the unit names, the role does not cross that exec, and so a root login
through such a program is a shell with no role. Run it in process when a console
root login must be admin.

A bare boot can start core and a console login. The desktop uses resources
from `initramfs.cpio`; test scripts use `test-initramfs.cpio`, which also
contains test programs and units. Test programs are never embedded in kifs.
The library aliases leave `/lib/firmware` writable for firmware from an
archive. The desktop waits for its application resources as well as a display.
Units are reloaded after completion to discover files added by the archive.
New product binaries and units need entries in `kernel/fs/kifs/contents.h`
and the dependency lists in `kernel/fs/kifs/Makefile`. Keep test units in the
test archive; core units must be available in kifs before that archive exists.
