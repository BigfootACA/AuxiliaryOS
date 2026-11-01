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

Product programs, libraries and base configuration are linked into the
kernel under `/kifs/bin`, `/kifs/lib` and `/kifs/etc`. Writable root directories
contain links preserving `/usr/bin`, `/usr/lib`, `/bin`, `/lib` and `/etc`.
A bare boot can start core and a console login. The desktop uses resources
from `initramfs.cpio`; test scripts use `test-initramfs.cpio`, which also
contains test programs and units. Test programs are never embedded in kifs.
The library aliases leave `/lib/firmware` writable for firmware from an
archive. The desktop waits for its application resources as well as a display.
Units are reloaded after completion to discover files added by the archive.
New product binaries and units need entries in `kernel/fs/kifs/contents.h`
and the dependency lists in `kernel/fs/kifs/Makefile`. Keep test units in the
test archive; core units must be available in kifs before that archive exists.
