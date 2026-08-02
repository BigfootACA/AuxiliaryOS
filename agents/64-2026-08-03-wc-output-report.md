# wc output-error report

Date: 2026-08-03

## Scope

- Audited all count-line output paths against host `wc` exit behavior.
- Replaced unchecked `printf()` and `put()` calls with bounded line formatting
  followed by checked `full_write()` output.
- Propagated formatting, allocation and write failures from per-input count
  lines and the multi-input `total` line.
- Reported output failures against standard output and returned status 1.

## Regression coverage

- Existing byte, character, word, line and display-width output.
- Single-file count output redirected to `/dev/full`.
- Multi-file count and total output redirected to `/dev/full`.

## Verification

- `git diff --check`
- In-tree `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 351 passed, 0 failed
- QEMU powered off normally with no kernel panic.
- The source and tests were committed as `b532f74`.
