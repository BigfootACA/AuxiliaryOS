# ADB daemon services

The USB and TCP transports authorize the host through the ADB key exchange.
By default, service workers and commands launched through `shell`,
`shell_v2` and `exec:` use the dedicated `shell` account (UID and GID 2000). They have
no supplementary groups or capabilities, and their child processes cannot
gain privileges on exec. A local socket sees the effective credentials and
PID of its device-side caller through `SO_PEERCRED`. A pathname socket and
ADB file sync use the selected account's filesystem permissions.

On an ordinary image, `adb root` selects root for new shell, exec and sync
requests on the current authenticated connection. Local sockets and
forward or reverse stream workers always use the shell account, even while
`adb root` is active, so they cannot inherit root-only socket capabilities.
A new ADB connection also starts with the shell account.

adbd starts every program of a root session in the control group
`/sys/fs/cgroup/adb-root`. If it cannot, the program does not start. What the
program forks stays in the group, in any process group or session, and also
after its stream has closed. Closing a stream or losing the connection does
not end background programs.

`adb unroot` restores the shell account on every transport, USB and TCP. It
closes the root streams of all of them, sync included, and kills everything
in the group and in any group below it, including what a program forks
meanwhile. It replies `adbd is running as shell` only once all of that has
ended. After about 2.5 seconds it replies `adb unroot failed` instead and
logs an error: new sessions use the shell account, but root programs may
still be running, and `adb unroot` can be run again. This also holds when it
fails because another `adb root` or `adb unroot` did not finish in time. An
`adb root` request that overlaps an unroot fails, or has its root mode
cleared by it. Both requests need an authenticated transport.

These are not ended by `adb unroot`:

* shell account sessions, and whatever `su` runs in them;
* services, which a service manager starts in groups of their own, also when
  a root shell asked for it;
* a program that root itself moved to a group outside `adb-root` by writing
  to its `cgroup.procs`. A daemon started in the background of a root shell
  is ended unless this was done.

An image built with `CONFIG_AUXINSTALL_ENFORCING=y` accepts only shell,
exec, and the `localabstract:auxinstall.status.v1` service request. The
device rejects reboot, file sync and other forwards before acknowledging
their streams.
The USB authentication bypass and TCP boot arguments are unavailable in
that build. Local administrators can configure TCP through the existing
root-only ipcbus methods. Ordinary builds retain the authenticated ADB
reboot service and forwarding features.

The installer status endpoint is `AUXINSTALL_STATUS_ENDPOINT` from
`include/auxinstall/service.h`: an AF_UNIX stream listener owned by root.
After connecting, ADB checks that listener's `SO_PEERCRED` and closes the
stream unless its UID is 0.
The installer must separately check `SO_PEERCRED` on each accepted socket
and authorize operations for the caller. Device commands that need installer
privileges connect to the same listener and also verify it is owned by
root. See `include/adb/service.h` for the socket name and shell account IDs.

ADB `OPEN` destinations support the following local services.

* `localabstract:<name>` connects to an abstract AF_UNIX stream socket.
* `localfilesystem:<path>` connects to a pathname AF_UNIX stream socket.
* `localreserved:<name>` is rejected with a `FAIL` response explaining that
  the namespace is unsupported.

Local streams are bridged in both directions until either endpoint closes or
the authenticated transport is lost. Local connects and both bridge
directions poll the session stop flag, and transport teardown shuts down both
streams before joining their workers. Worker joins have a five-second upper
bound; a state that cannot reach it is retained rather than freed under a
still-running worker. Bridge objects are reference counted, so a reader that
exits after the join deadline releases its stream and buffers without
leaving the session eligible for reuse.

Reverse forwarding is controlled with these ADB services.

* `reverse:forward:<device-spec>;<host-spec>` installs or replaces a rule.
* `reverse:forward:norebind:<device-spec>;<host-spec>` rejects an existing
  device endpoint with `EEXIST`.
* `reverse:list-forward` returns a length-prefixed list with one
  `(reverse) device-spec host-spec` entry per line.
* `reverse:killforward:<device-spec>` removes one rule.
* `reverse:killforward-all` removes all rules.

Device endpoints are `tcp:<port>` and `localabstract:<name>`.  TCP listeners
bind the IPv4 loopback address only and reject ports below 1024.  A host
connection accepted by a reverse listener causes the daemon to send an ADB
`OPEN` for the configured `host-spec`, then bridges that stream with the
accepted device socket.  A listener that fails to accept is disabled instead
of remaining visible without a worker.  An idle listener waits for socket
readiness instead of spinning.

Rules belong to one authenticated transport.  A transport reset, USB
deconfiguration, authentication restart, or gadget reconfiguration closes
all reverse listeners and their active streams.  Each transport accepts at
most 16 rules and 8 simultaneous reverse connections.  Unauthenticated
transports cannot create local or reverse services.  The complete reverse
specification and an AF_UNIX socket name have separate length limits, so a
valid `localabstract:` name is not shortened by the spec buffer.

The device banner advertises only features implemented by the existing
daemon.  Local and reverse services do not add a non-standard feature name.
