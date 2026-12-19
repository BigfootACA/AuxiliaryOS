# Background work during screen standby

Use `standbyctl run -- command [args...]` to defer the start of one background
command. The waiting process executes the command with its own credentials
after admission. The service never receives a command, opens a client path,
or starts a process. `standbyctl check` makes the same decision without waiting
and exits with status 75 when work is deferred.

A trusted display controller reports the system's screen state by writing the
`Screen` property with `{off: BOOL}`. `standbyctl screen off` and
`standbyctl screen on` use this property. It reports display state; it does
not blank a display. The current desktop has no system-wide display power
transition wired to this property. An administrator can call these commands
from the script that manages displays until that integration is added. A lock
screen, idle input, or a hidden framebuffer layer does not count as screen-off.
On boot or service restart the screen policy permits work until a fresh
screen-off report arrives.

While off, the service admits ordinary work in the 10 seconds beginning one
minute after the off transition and every minute thereafter, using monotonic
time. A repeated report of the same state has no effect on the schedule.
Screen-on admits immediately. An administrator can use
`standbyctl exempt UID on` and `standbyctl exempt UID off` to add and remove
exceptions. These apply to the caller's effective UID: apps sharing a Unix
account share its exemption. The read-only `Exempt` property publishes the
bounded list. `standbyd` saves it in `/run/standby-exempt` and restores it after
a service restart. `/run` is cleared on reboot, so the list starts empty then.

An admission allows the caller to begin work. A change of policy does not stop
already admitted work. This is cooperative background work admission; there
is no process freezing, per-package usage accounting, implicit network
restriction, or wake from system suspend. A job scheduler can use `Admit` as
an additional gate when claiming new work, alongside its own conditions.

The esysmgr unit reserves `/system/standby` and starts during base boot. The
client must receive success from `Admit` before starting work.
ADB, log, and security services must not call `Admit`.

| Member | Shape | Caller and result |
| --- | --- | --- |
| `Screen` | Property `{off: BOOL, off_since: INT}`; writes take `{off: BOOL}` | Readable by all; only root may write. |
| `Exempt` | Read-only property `[UID, ...]` | Readable by all; restored from `/run` after standbyd restarts. |
| `SetExempt` | Method `{uid: INT, exempt: BOOL}` | Root action. Add or remove a UID, up to 64 entries. |
| `Admit` | Method `{wait: BOOL}` | Any caller. If deferred, either wait or return EAGAIN. |
| `Events` | Channel `{decision: "admitted" | "deferred" | "expired"}` | Admission events without caller identity. |

Waiting uses one server deadline for the earliest useful wakeup. Each
effective UID can hold up to two waits (EDQUOT); the entire service can hold
64 (ENOSPC). A canceled or disconnected call releases its slot. A wait that
cannot be served within 65 seconds returns ETIMEDOUT. Failures, including
service loss, do not launch the caller's command.
