# ADB daemon services

The USB and TCP ADB transports accept a host stream only after the normal
ADB key exchange has authorized the host.  The device-side service worker is
a kernel task with effective UID and GID 0.  A local socket therefore sees the
worker's kernel-task PID and root credentials through `SO_PEERCRED`.  A
pathname socket still goes through the filesystem's ordinary path lookup and
permission checks.  The daemon does not forge peer credentials or bypass those
checks.

ADB `OPEN` destinations support the following local services.

* `localabstract:<name>` connects to an abstract AF_UNIX stream socket.
* `localfilesystem:<path>` connects to a pathname AF_UNIX stream socket.
* `localreserved:<name>` is rejected with a `FAIL` response explaining that
  the namespace is unsupported.

Local streams are bridged in both directions until either endpoint closes or
the authenticated transport is lost.

Reverse forwarding is controlled with these ADB services.

* `reverse:forward:<device-spec>;<host-spec>` installs or replaces a rule.
* `reverse:forward:norebind:<device-spec>;<host-spec>` rejects an existing
  device endpoint with `EEXIST`.
* `reverse:list-forward` returns a length-prefixed list with one
  `(reverse) device-spec host-spec` entry per line.
* `reverse:killforward:<device-spec>` removes one rule.
* `reverse:killforward-all` removes all rules.

Device endpoints are `tcp:<port>` and `localabstract:<name>`.  TCP listeners
bind the IPv4 loopback address only.  A host connection accepted by a reverse
listener causes the daemon to send an ADB `OPEN` for the configured
`host-spec`, then bridges that stream with the accepted device socket.

Rules belong to one authenticated transport.  A transport reset, USB
deconfiguration, authentication restart, or gadget reconfiguration closes
all reverse listeners and their active streams.  Each transport accepts at
most 16 rules and 8 simultaneous reverse connections.  Unauthenticated
transports cannot create local or reverse services.

The device banner advertises only features implemented by the existing
daemon.  Local and reverse services do not add a non-standard feature name.
