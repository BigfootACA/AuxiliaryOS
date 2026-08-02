# stat format report

Date: 2026-08-03

## Scope

- Compared the applet with the host `stat --help` interface.
- Replaced the leading-only option parser with local `getopt_long()` handling,
  including option permutation, `--`, unique long-option abbreviations, and
  applet-owned help.
- Added `-t, --terse` and `--printf`, with escape processing and the correct
  trailing-newline distinction from `-c, --format`.
- Preserved a trailing `%` as a literal instead of reading beyond FORMAT.
- Added formatting flags, widths, precisions, file-system and device number
  prefixes, preferred block size, raw device values, and numeric timestamps.
- Added socket and setuid, setgid, and sticky-bit mode rendering.
- Checked formatted and default output failures.
- Updated help to document every implemented option and format directive.

## Verification

- `git diff --check`
- `make -j4 all`
- `make device.dtb QEMU_SMP=1`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 339 passed, 0 failed
- QEMU powered off normally with no kernel panic.
- Verified trailing percent output, width and zero padding, `%Hd`, `%Ld`,
  `%Hr`, `%Lr`, escape processing, terse field count, option placement, and a
  unique `--printf` abbreviation.

Two earlier QEMU runs found test-fixture assumptions. The first used a target
shell string assertion, and the second assumed the host `/dev` file-system
device number. Both fixtures were replaced with byte comparisons and target-
independent expectations before the successful final run.

