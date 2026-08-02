# strings streaming byte scan report

Date: 2026-08-03

## Scope

- Compared toolbox `strings` with the host binutils help and byte-mode behavior.
- Replaced whole-file `read_all()` scanning with bounded-memory streaming.
- Preserved strings across read-buffer boundaries and tracked source byte offsets.
- Added option permutation and `--` through libc `getopt_long`.
- Added `-a`/`--all`, bare `-`, historical `-NUMBER`, `-w`, and `-s`.
- Corrected `-- -` to open a literal file named `-` rather than standard input.
- Expanded help with every byte-scanning option implemented in this batch.

## Verification

- `make -j4 all`
- `make device.dtb QEMU_SMP=1`
- ARM64 QEMU TCG, Cortex-A710, one CPU: `323 passed, 0 failed`
- QEMU powered off normally with no kernel panic.
- Tests cover option placement, all-whitespace runs, custom separators, bare `-`,
  a literal dash file after `--`, an across-buffer string, invalid options, and help.
- `git diff --check`
- `strings.c` is 177 lines and `longopts.c` is 298 lines.
- Confirmed the worktree was clean after source commit `e83b72d`.

## Remaining host features

- `-e` encodings and non-locale Unicode display modes are feasible follow-up work.
- Native ELF `-d` data-section scanning is feasible with the repository ELF types.
- `-T` support for all host BFD targets requires libbfd or equivalent format parsers.
- Exact `--unicode=locale` behavior requires locale support absent from this libc.
- `@FILE` response parsing remains feasible but needs compatible quoting rules.
