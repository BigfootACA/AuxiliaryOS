# wrapper argument report

Date: 2026-08-03

## Scope

- Preserved the option boundary between `nohup`, `setsid`, and `timeout` and
  the programs that they execute.
- Moved `setsid` and `timeout` option parsing into the applets with
  `getopt_long()` and stopped parsing at the first program or duration
  operand, matching the host utilities.
- Kept a leading `--` command separator and supported local `--help` handling.
- Documented the `setsid -h, --help` option.
- Added focused regression coverage for wrapped command arguments named
  `--help`, `--wait`, and `--verbose`.

## Verification

- `git diff --check`
- `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 337 passed, 0 failed
- QEMU powered off normally with no kernel panic.
- Verified that wrapper-owned options are parsed while option-looking child
  arguments remain unchanged.

