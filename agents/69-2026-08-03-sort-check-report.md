# sort check-mode report

Date: 2026-08-03

## Scope

- Compared check-mode options, diagnostics and statuses with host GNU `sort`.
- Added `-C` and `--check=quiet|silent|diagnose-first`, including unique value
  abbreviations.
- Reported the input name, one-based line number and first disordered record.
- Used NUL as the check diagnostic delimiter under `-z`.
- Rejected mixed diagnostic/quiet modes, output files and multiple inputs.
- Kept status 1 for disorder and invalid `--check` values, while using status 2
  for option conflicts, input failures, output failures and diagnostic write
  failures.
- Documented all supported check forms in `sort --help`.

## Regression coverage

- Diagnose-first and abbreviated silent checking.
- Strict duplicate checking with `-c -u`.
- `-c/-C`, `-c/-o` and multiple-input conflicts.
- No output-file creation after a check/output conflict.
- Missing input, standard-output failure and diagnostic failure on `/dev/full`.

## Verification

- `git diff --check`
- In-tree `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 353 passed, 0 failed.
- Userspace init exited with status 0 and the system powered off normally.
- The source and tests were committed as `35d9fd9`.
