# Toolbox compatibility audit completion report

Date: 2026-08-03

## Scope

- Completed the current host-help audit batch for toolbox and ktools commands.
- Added GNU-style signal controls to `kill`, regular-expression and wait modes
  to `killall`, comma-separated omissions to `pidof`, and ABI-backed selection,
  formatting and sorting to `ps`.
- Added ASCII and UTF-8 tree rendering to `pstree`.
- Added multibyte encoding modes to `strings`.
- Added descriptor following, PID monitoring and fractional polling intervals
  to `tail`.
- Added variable width and precision, `%q`, Unicode escapes and strict escape
  validation to `printf`.
- Applied Linux baud constants and terminal modes in `getty`, and implemented
  login environment preservation.
- Made cross-filesystem `mv` replacement safe for symbolic links, directories
  and partial failures.
- Removed PCI and MTD parser paths that could not perform their advertised
  operations, while retaining the operations backed by current kernel ABIs.
- Added unique long-option abbreviation handling and aligned command help with
  the behavior implemented by each applet.
- Removed command output that described unavailable implementation paths.

## Subagent participation

- The help-audit agent reviewed `kill` and `ls`, expanded the `ls` help checks,
  and diagnosed the 4095-byte `execve` argument limit reached by the combined
  help regression.
- The cross-filesystem agent implemented and reviewed the `mv` fallback, then
  diagnosed test assumptions involving `$!`, login exit status propagation and
  nested shell quoting.
- The main agent integrated the changes, corrected the regression design,
  completed the remaining command work and organized the commits.

## Regression coverage

- Added focused scripts for strings encodings, tail following, login/getty,
  cross-filesystem moves, printf formatting, kill, killall/pidof, ps/pstree and
  complete `ls` help behavior.
- Split the general help and `ls` help scripts so every `sh -c` argument remains
  below the kernel argument-copy limit.
- Avoided relying on shell `$!` expansion, which is outside this command audit.
- Used stable PID 1 and PPID 0 selections where the 128-entry task snapshot can
  omit newly created processes late in the full test run.

## Verification

- `git diff --check` passed.
- In-tree `make -j4 all` passed.
- ARM64 QEMU TCG with Cortex-A710 and one CPU completed normally.
- Memory management self-test: 257 passed, 0 failed.
- Userspace and device regression: 375 passed, 0 failed.
- The generated `commands.lst` and `kernel.sym.cmd` names are absent from all
  refs and from the reachable Git object list.
- No changes were pushed.

## Local commits

- `6a09e4a` `toolbox: add strings encoding modes`
- `bdcf2f9` `toolbox: add tail follow support`
- `1927f73` `toolbox: extend printf formatting`
- `bba9d2b` `toolbox: improve login and getty handling`
- `74db962` `toolbox: harden cross-device moves`
- `0f79b21` `ktools: remove unsupported option paths`
- `ad49d45` `toolbox: remove unavailable command paths`
- `45b5903` `toolbox: expand kill and ps controls`
- `0162911` `toolbox: improve killall and pidof parsing`
- `c41485d` `toolbox: improve pstree rendering and options`
- `de5ec01` `toolbox: refine long option dispatch`
- `1ae9cd2` `toolbox: align command help with behavior`
- `61c26cf` `test: cover expanded toolbox behavior`

## ABI-limited features left out

- Hard-link creation requires `linkat`.
- Timestamp preservation and complete `touch` behavior require `utimensat`.
- Ownership, extended attributes, ACLs and security contexts require additional
  filesystem syscalls.
- FIFO and socket node creation require kernel creation ABIs.
- Complete process reporting requires UID/GID, argv, CPU time, TTY, memory,
  namespace and pidfd data. The current task snapshot exposes only 128 entries
  containing PID, PPID, PGID, SID, state and a 31-byte name.
- Floating-point `printf` conversions require a libc `strtod` implementation.

No placeholder or no-op command behavior was added for these items.
