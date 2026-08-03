# Coreutils toolbox expansion report

Date: 2026-08-03

## Scope

- Expanded `ls`, `cp`, `mv`, `rm`, `date`, `nl`, `wc`, `stat`, and `tac`
  toward the host GNU coreutils command-line behavior supported by the current
  kernel and libc ABIs.
- Added long options, option permutation, `--` handling, version output, and
  complete help for the newly implemented behavior.
- Added libc `fnmatch()` and its public header for wildcard filtering.
- Corrected shell expansion for single quotes inside double quotes and for a
  literal dollar sign before a closing quote. The defect was exposed by the
  new `ls` and `stat` quoting regressions.
- Added an `LTO=0` build switch. The default remains `LTO=1`; the switch permits
  optimized ARM64 validation when the freestanding kernel cannot provide an
  LTO-generated `__udivti3` helper.

## Implementation

### `ls`

- Added name, size, time, version, extension, width, reverse, and unsorted
  ordering, plus directory-first grouping.
- Added recursive traversal with followed-symbolic-link cycle detection and
  command-line/all/no-dereference policies.
- Added comma, NUL, vertical, horizontal, single-column, and long formats.
- Added block scaling, human and SI sizes, inode/block columns, numeric or
  named ownership, full timestamps, indicators, colors, and hyperlinks.
- Added ignore/hide patterns through libc `fnmatch()`, backup filtering, and
  literal, escape, question-mark, double-quote, shell, and shell-escape styles.

### `cp`, `mv`, and `rm`

- Added simple, numbered, and existing backup policies, including GNU
  maximum-number behavior, environment controls, and suffix overrides.
- Added safe same-entry, directory-type, dangling-link, destination-removal,
  target-directory, no-target-directory, parent-path, and trailing-slash
  handling.
- Added command-line/all/no symbolic-link dereference policies, recursive
  symbolic-link cycle rejection, symbolic-reference copies, and dynamic
  symbolic-link target reads.
- Added sparse always/never copying, recursive special-file content copying,
  no-copy cross-device moves, update modes that do not depend on timestamps,
  interactive replacement, debug, and verbose output.
- Added `rm` always/once/never prompting, validation before the once prompt,
  directory removal, verbose output, and root preservation controls backed by
  the available device metadata.

### Date, text, and metadata commands

- `date` now uses `getopt_long()`, supports file-fed dates, RFC 3339 output,
  fractional positive and negative epochs, last-option-wins RFC/ISO selection,
  dynamic output buffers, and additional format flags and widths.
- `nl` now supports header/body/footer styles, section delimiters, regular
  expression selection, blank-line joining, continuation across sections,
  number formats, negative values, and overflow checks.
- `wc` now handles UTF-8 across read boundaries, display widths, form-feed
  resets, dynamic numeric widths, NUL-delimited input lists, total modes, and
  invalid file-list entries without abandoning later names.
- `tac` now supports literal NUL records, POSIX basic regular-expression
  separators, newline anchors, before mode, and empty/zero-length expression
  edge cases.
- `stat` now provides dynamically quoted names and link targets, account-name
  lookup, formatted timestamps, device-type lines, and version output.
- `cut -n` is accepted as the host-compatible ignored option.

## Subagent participation

- The copy audit agent reviewed overwrite ordering, dangling symbolic links,
  backup numbering, directory replacement, interactive removal ordering, and
  ABI-dependent options. Its findings drove the copy/move/rm safety changes
  and the removal of options that could not be truthful.
- The date/stat audit agent reviewed fractional epochs, date format flags,
  Unicode counting, `nl`, regular-expression `tac`, dynamic link targets, and
  quoting. It later isolated the shell expansion defect behind the optimized
  `ls` and `stat` regression failures.
- The tests/help audit agent reviewed host help coverage, option drift, direct
  `fnmatch()` coverage, recursive link cycles, backup policies, and test
  assumptions. The main agent integrated and extended those regressions.

## Regression coverage

- Added direct `fnmatch()` checks for `?`, bracket ranges, escaping,
  `FNM_PATHNAME`, `FNM_PERIOD`, and `FNM_CASEFOLD`.
- Added focused `ls` checks for ordering, grouping, filtering, formats, widths,
  NUL records, colors, hyperlinks, quoting, dereference ordering, and recursive
  symbolic-link cycles.
- Added copy/move checks for backup modes and numbering gaps, environment
  controls, same-file backup behavior, dangling destinations, symbolic-copy
  prompting, parents, sparse data, special contents, directory replacement,
  and dereference policies.
- Added date, `wc`, `nl`, `tac`, `stat`, `rm`, complete help, and version
  regressions. Updated older BusyBox-style `ls` and `wc` expectations to match
  the implemented GNU behavior for redirected output.
- Corrected storage-tool regression assumptions: driver self-tests can expose
  a real size for major 8 device nodes, and the local shell `test` applet does
  not implement `-b`.

## Verification

- `git diff --check` passed.
- A clean in-tree optimized ARM64 build passed with:

  ```sh
  make clean
  make -j4 OPTIMIZE=2 LTO=0 all
  ```

- The final in-tree incremental build after regression fixes completed in
  approximately eight seconds.
- One final full ARM64 QEMU TCG boot used Cortex-A710 and one CPU. It combined
  all kernel suites, the complete userspace regression, and a 512 KiB memory
  pattern test in a single configuration to avoid the previous repeated boot
  matrix.
- Final QEMU results:
  - memory management: 257 passed, 0 failed
  - filesystem: 175 passed, 0 failed
  - scheduler: 55 passed, 0 failed
  - userspace `ktest`: 448 passed, 0 failed
  - kernel memory patterns: 37 passed, 0 failed, 0 bad words
  - all regulator, GPIO/pinctrl, input, USB, AT24, SPI, W25Q, SCSI, AHCI, and
    VirtIO auxiliary suites reported zero failures
  - normal poweroff after 166.36 seconds
- Full log: `/tmp/coreutils-green.log`.
- Elapsed-time record: `/tmp/coreutils-green.time`.
- `commands.lst` and `kernel.sym.cmd` are ignored build products and are absent
  from every Git ref.
- No changes were pushed.

## Local commits

- `f4f2b1a` `build: allow optimized builds without LTO`
- `4358ccd` `libc: add fnmatch interface`
- `a713963` `toolbox: add shared coreutils support`
- `36b68c3` `toolbox: expand ls compatibility`
- `9f7490f` `toolbox: harden copy and removal commands`
- `dc2a52c` `toolbox: expand date parsing and formatting`
- `2a76ab3` `toolbox: expand text processing commands`
- `4f0cbe2` `toolbox: expand stat metadata formatting`
- `60c44d6` `toolbox: reduce which stack usage`
- `22cfce2` `sh: fix nested quote expansion`
- `235ee80` `toolbox: align coreutils help with behavior`
- `2b4ab5a` `test: cover expanded coreutils behavior`

## ABI-limited features left out

- The current `stat` ABI sets fixed inode and link counts, zeros most device,
  ownership, and timestamp fields, and derives allocated blocks from logical
  size. Accurate inode/time/user/group sorting, cross-filesystem detection,
  automatic sparse detection, and `--preserve-root=all` cannot be implemented
  reliably until that ABI is extended.
- Hard links and preserve-links require `linkat`. Ownership, mode, timestamp,
  ACL, extended-attribute, security-context, and reflink preservation require
  additional filesystem interfaces.
- `mv --exchange` requires `renameat2`.
- `date --set` and `--resolution` require clock-setting and clock-resolution
  interfaces. Complete locale and timezone database behavior is also absent.
- `stat -f`, statx cached modes, birth time, and mount-table reporting require
  filesystem and mount metadata not exposed to userspace.

No placeholder, no-op, or unavailable-feature text was added to command help.
