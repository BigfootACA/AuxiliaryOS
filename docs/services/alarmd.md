# Alarm service

Alarmd is the single owner of the RTC alarm. Other services, including the
future autosleep policy, must program wake alarms through `/system/alarm`
rather than writing `/kernel/rtc` directly. Autosleep will be moved to this
interface in a follow-up.

## Storage and lifecycle

Alarmd stores its queue at `/data/auxiliaryos/alarmd/state` on the existing
persistent ext `/data` volume. It does not create or mount a separate path.
The service unit requires and follows `dropbox-storage-ready`, which becomes
ready only after `confd` sees a writable ext4 `/data` mount. The daemon also
checks `/data`, `/data/auxiliaryos`, and `/data/auxiliaryos/alarmd` before
touching state or publishing its bus objects, and keeps the alarmd directories
root-owned mode 0700. The state file is root-owned mode 0600.

Alarmd does not wait for `/kernel/rtc`, because that bus root always exists.
Boards without RTC alarm support start the unit, log one
`no RTC alarm support` line, and exit 0, leaving the unit stopped/success
without a restart. The unit has a 30 second start timeout and 10 second stop
timeout, and retries a failed daemon five times in one hour with a 30 second
delay; a persistent failure then remains explicitly failed without a respawn
loop.
A missing, read-only, or non-ext `/data` volume is a storage failure and
returns a failed unit result; it is not reported as missing RTC support.

Transient RTC errors, including `IPCBUS_MSG_LOST`, `IPCBUS_MSG_HANGUP`, and
failed RTC reads or writes, are retried with exponential backoff from 100 ms
to 30 seconds and the backend is rebuilt instead of terminating the daemon.
Repeated occurrences of the same error are logged once until a success resets
the backoff. Permanent RTC capability errors (`EOPNOTSUPP`, `EPERM`, `EACCES`,
`ENOSYS`) switch the daemon to its userspace timer so queued alarms
continue to fire without further hardware retries. Fatal state failures other
than `ENOSPC` still exit so the manager can restart the service. An `ENOSPC`
commit during delivery keeps the daemon running, backs off, and does not send
the already-delivered event again before restart.

A successful Set or Cancel has synced both the file and its directory. An
error while syncing a published replacement means its durability is unknown;
the running queue and RTC use the replacement and the service reports the
error. Malformed state is renamed to `state.bad` and logged before starting
with an empty queue. Startup tightens a root-owned legacy state directory to
0700 and the state file to 0600.

## Bus interface

`/system/alarm` exposes root-only `Set` and `Cancel` methods, a root-only
`Alarms` read-only property (a sorted array of queued alarms), a read-only
`Capabilities` property, and the root-only `Events` channel. There is no
`List` method; the Alarms property is the only list interface. `Capabilities`
reports `granularity_sec`, `range_min_sec`, `range_max_sec`, `horizon_sec`,
and `max_alarms` from the selected RTC backend and service quota.

RTC `/Capabilities` reports `granularity_sec`, `range_min_sec`,
`range_max_sec`, and `horizon_sec` in addition to `set_alarm`. The
`range_min_sec` and `range_max_sec` fields bound absolute Unix deadlines;
`horizon_sec` bounds how far ahead the hardware can distinguish a repeating
alarm, with 0 meaning no relative horizon limit. Day-of-month-only alarms
(HYM8563, DS1337, RX8130) advertise a 28 day horizon, time-of-day alarms
(RS5C372) one day, and month/day alarms (M41T80, MCP794XX) one year. Alarm
deadlines are aligned up to the RTC granularity for hardware programming. Set
rejects deadlines outside the absolute RTC range with `ERANGE`. For deadlines
outside the RTC horizon, alarmd programs a one-shot wake no later than the
current RTC time plus that horizon, then re-evaluates and re-arms after every
wake until the deadline fits. Intermediate RTC targets are rounded down to the
provider's granularity, and the matching userspace timer uses that boundary so
coarse RTCs do not cause repeated immediate reprogramming. This wake can resume
a system suspended while the alarm is pending. If a safe boundary cannot be
represented by the RTC's absolute range, alarmd tracks it with the userspace
timer instead. After programming the RTC, alarmd reads the RTC time again and
re-evaluates if the hardware deadline has already been reached; it only
delivers the alarm once wall time reaches its deadline.
An `AlarmEvents` event is delivered only after the RTC time reaches the armed
hardware deadline.

Only the earliest queued alarm is programmed in the RTC; all alarms are
queued in order. The daemon wakes on RTC events, bus activity, and clock
changes reported by the RTC `Changed` channel and a realtime timerfd with
`TFD_TIMER_CANCEL_ON_SET`. The timerfd also cancels and wakes on clock steps,
including `syscall_time_resync` when an RTC takes over the system clock. Its
poll timeout is the earliest deadline and it waits forever while idle, so an
idle daemon performs no polling or RTC RPCs; a pending retry waits for its
backoff instead of spinning on an overdue alarm.

Delivery is at-least-once. An Events message is sent before the alarm removal
is committed to state; if sending fails the alarm remains queued and the
committed state is unchanged. Alarms already expired at boot are emitted only
after the Events channel exists. A crash between sending and committing can
deliver the same alarm again after restart. An `ENOSPC` commit retry
suppresses the duplicate event until the daemon restarts or the commit
completes. If an RTC read fails, overdue alarms still take the userspace
delivery path.

The Events channel does not acknowledge delivery: with no subscriber an event
is currently treated as delivered. Keeping missed alarms until an explicit
acknowledgement must be added before autosleep policy depends on this
interface. Boot-time expired alarms with no subscriber are sent after the
channel is created and then removed, so they are dropped when nobody is
listening; durable missed-alarm retention and acknowledgement remain a
follow-up before autosleep uses this interface. Subscribers must deduplicate
at-least-once Events by their alarm `id`.
