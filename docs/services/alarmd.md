# Alarm service storage

Alarmd is part of the base boot group and stores its queue at
`/var/lib/alarmd/state`. The system's existing persistent `/var/lib` mount must
be established by the installation before the base group starts. Alarmd does
not create or resolve a separate state volume. The mount implementation must
receive the stable device path selected by the installation, since this service
does not add `LABEL=` or `UUID=` parsing.

The daemon checks that `/var/lib` is a writable persistent volume before
touching the RTC alarm or publishing its bus methods. Without that mount, the
service stays unavailable. Keep the mount and its path under root control.
When upgrading, copy a trusted legacy `ALARM1` state file to
`/var/lib/alarmd/state` before starting alarmd. Startup tightens a root-owned
state directory to 0700 and the state file to 0600.

A successful Set or Cancel has synced both the file and its directory.
An error while syncing a published replacement means its durability is
unknown. The running queue and RTC use the replacement, and the service
reports the error. At boot alarmd loads the queue, drops elapsed deadlines,
and programs the earliest future alarm. Malformed state is renamed to
`state.bad` and logged before starting with an empty queue.
