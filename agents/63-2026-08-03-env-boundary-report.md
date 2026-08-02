# env isolation and command-boundary report

Date: 2026-08-03

## Scope

- Compared the implemented interface with host GNU env behavior.
- Fixed `env -i COMMAND` and lone `-` so the generated environment is actually
  terminated at the first entry instead of leaking the inherited environment.
- Moved env to a local non-permuting `getopt_long()` parser with unique long
  abbreviations and local `--help` handling.
- Made the first assignment or COMMAND the option boundary so all COMMAND
  arguments, including `--help`, `--null` and `--unset`, remain unchanged.
- Continued to process assignments and the optional lone `-` after `--`.
- Removed the artificial 255-byte assignment-name limit and accepted the empty
  assignment name like the host command.
- Rejected empty or `=`-containing `--unset` names with env failure status 125.
- Removed obsolete global long-option rewrites and documented the command
  boundary.

## Regression coverage

- Empty-environment command execution without inherited variable leakage.
- NUL output, argv0, chdir and missing-command status behavior.
- Assignments after `--` and lone `-` after `--`.
- Empty and longer-than-255-byte variable names.
- Invalid unset names.
- Child arguments named `--help`, `--null` and `--unset=X`.
- Child `ls --help` dispatch and unique env long-option abbreviations.

## Verification

- `git diff --check`
- In-tree `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 351 passed, 0 failed
- Repeated the full QEMU run after hardening long-name comparisons; the second
  run also passed 351 tests with 0 failures and powered off normally.
- The source and tests were committed as `37e991e`.
