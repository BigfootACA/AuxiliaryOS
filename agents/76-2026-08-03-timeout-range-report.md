# timeout range and watchdog report

Date: 2026-08-03

## Scope

- Compared duration and signal parsing with host GNU `timeout`.
- Removed the artificial ten-year duration limit.
- Accepted `inf`, `infinity`, overflowing positive exponents and optional time
  suffixes on infinite values.
- Rounded every positive sub-microsecond duration up to the minimum sleep.
- Added all standard Linux signal names plus `RTMIN+N` and `RTMAX-N`, with an
  optional `SIG` prefix.
- Made watchdog sleep and signal failures kill the managed command, report an
  error event and return status 125.
- Consumed all watchdog events so a later error overrides an earlier timeout
  notification.
- Documented the expanded duration and signal forms.

## Regression coverage

- Durations beyond ten years, an overflowing exponent and infinity.
- `RTMIN+1`, `SIGRTMAX-1` and an additional standard signal name.
- A positive sub-microsecond timeout expiring with status 124.
- Range tests run in an isolated child script.

## Verification

- `git diff --check`
- In-tree `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 359 passed, 0 failed.
- Userspace init exited with status 0 and the system powered off normally.
- The source and tests were committed as `647d5eb`.
