# grep CLI and output report

Date: 2026-08-03

## Scope

- Compared the implemented `grep` command-line behavior with the host GNU grep
  help and option parser.
- Moved `grep` to its own `getopt_long()` parser so short options with attached
  arguments, option permutation, unique long-option abbreviations and `--` all
  follow the libc parser behavior.
- Added `--no-ignore-case` and made `-E`, `-F` and `-G` mutually exclusive with
  the last occurrence taking effect.
- Removed the obsolete global long-option rewrites for `grep`.
- Checked every selected-line, line-number, filename-prefix and count write.
  Output failures now return grep trouble status 2; quiet matches still return
  status 0 because they produce no output.
- Updated help for the newly implemented parser behavior without describing
  unavailable features.

## Regression coverage

- Attached `-ePATTERN` arguments.
- Options after pattern and file operands.
- Unique long-option abbreviations and `--no-ignore-case`.
- Last-option-wins behavior for `-E` and `-F`.
- `--` followed by a dash-leading file name.
- Normal, count and filename-prefixed output sent to `/dev/full`.
- Quiet matching with stdout redirected to `/dev/full`.
- Help text for the implemented options and operand permutation.

## Verification

- `git diff --check`
- In-tree `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 345 passed, 0 failed
- QEMU powered off normally with no kernel panic.
- The source and tests were committed as `ed9d675`.
