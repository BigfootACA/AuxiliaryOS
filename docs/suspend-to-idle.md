# Suspend to idle

Autosleep is off by default. The first backend is the arm64 scheduler
freezer and interruptible CPU idle. Enable backend discovery with the
`s2idle_backend` boot parameter only on a configuration known to retain
its clockevent, interrupt routing and live RTC while CPUs are idle.
The PL031 RTC is the first supported wake source. The kernel rejects
autosleep if a timed reboot watchdog is enabled.

The kernel object is `/kernel/power/suspend`:

- `Acquire`: map with `tag` and `timeout_ms`; the reply contains an integer
  `id`. Requires effective `CAP_BLOCK_SUSPEND`.
- `Release`: map with `id` on the acquiring bus and the same effective UID.
- `StartAutosleep`: null on a dedicated bus. The bus controls the policy until
  it closes or an administrator stops it.
- `StopAutosleep`: null. Cancels an attempt in progress.
- `Status`: read-only snapshot of capabilities, active holds, phase, cycle and
  result.
- `Transitions`: read-only events for completed attempts, with the status
  sequence, cycle, result, reason and errno.

Policy methods require real and effective UID 0 and effective CAP_SYS_ADMIN.
Use synchronous calls. Lease tags are 1–32 ASCII letters, digits or `._-`;
each acquisition is independent, including those with the same tag.
Timeouts are 1–300000 ms on the monotonic clock. Last bus close also releases
its leases. Limits are eight leases per bus, 32 per effective UID and
128 in the core.

Alarmd is the single owner of the RTC alarm. Until autosleep policy is routed
through `/system/alarm` in a follow-up, the low-level RTC `SetAlarm` path is
only a kernel test facility; new userspace policy must not program the RTC
directly. The current `/system/alarm` Events channel has no acknowledgement,
so missed-alarm state must be added before autosleep relies on it. Boot-time
expired alarms with no subscriber are dropped after their unacknowledged
event is treated as delivered. Without an
armed alarm, autosleep waits awake. After the last hold is released, the
worker checks the wake epoch, freezes tasks, parks the secondary CPUs and
checks eligibility again. A confirmed RTC IRQ records the wake and keeps a
hold until the normal RTC event work completes. It consumes the armed wake
request; another alarm must be programmed for the next cycle. Other
interrupts can interrupt the CPU wait without thawing tasks. A 30-second
safety deadline thaws and disables autosleep if no wake arrives.

Read `Status` after a lost event or sequence gap. `entries` counts
transitions into idle; `resumes` counts those that completed thaw, including
safety recovery. `aborts` counts attempts that never entered idle.
`last_reason=rtc` with `last_errno=0` identifies a successful RTC resume;
`rtc_events` counts confirmed armed RTC interrupts, even outside idle.
`idle_ms` accumulates time from idle entry through thaw. There is a
retry delay after each attempt.

Before the freeze, drivers that implement both `suspend` and `resume`
quiesce their devices, consumers and children before their suppliers and
parents; after the thaw they resume in the reverse order. A device whose
running consumer or child has no callbacks is skipped and stays up. A
refusal or failure aborts the attempt with `last_reason=device`, the
callback's errno and `last_device` naming the device; the devices already
suspended resume first. A resume error, in that rollback or after idle,
stops autosleep and names the device in `last_device`;
`device_resume_errors` and `device_skipped` count the last attempt. The
`Transitions` event carries the same `device`. See
`include/kernel/core/device-pm.h` for the driver rules.

A machine transition waits for a running attempt, its device phase
included: kexec and EFI ExitBootServices give up with EBUSY after 10 s, a
suspend request through reboot fails with EBUSY, and other reboot modes log
the device still in its callback and proceed. In that case reboot notifiers
run while devices may still be suspended or inside a callback.

Firmware suspend and clock accounting are unchanged. The backend does not
advertise eligibility from a device tree label alone.
