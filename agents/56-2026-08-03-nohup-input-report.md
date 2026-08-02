# nohup input report

Date: 2026-08-03

## Scope

- Compared terminal input handling with the host `nohup --help` contract.
- Opened `/dev/null` write-only before replacing a terminal standard input,
  making the resulting descriptor unreadable instead of returning normal EOF.
- Updated help to describe the unreadable descriptor behavior.
- Extended wrapper regression coverage to distinguish direct `/dev/null` EOF
  from a failed read through `nohup`.

## Verification

- `git diff --check`
- `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 339 passed, 0 failed
- QEMU powered off normally with no kernel panic.
- Verified that `cat </dev/null` succeeds while `nohup cat` with terminal input
  fails to read its standard input.

