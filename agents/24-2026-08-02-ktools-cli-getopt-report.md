# Ktools CLI and libc getopt Completion Report

Date: 2026-08-02

## Outcome

The standard option parser now lives in the userspace libc rather than in
ktools. It exports `getopt()`, `getopt_long()`, `getopt_long_only()`, the
standard parser globals, GNU-style operand permutation, long-option
abbreviations, `--`, optional arguments, and reset behavior.

All 30 ktools applet entry points now use the libc `getopt_long()` interface.
The I2C, GPIO, MTD, PCI, and USB command families gained long options,
arbitrary-position options, expanded help, attached option arguments, and
explicit failures for unavailable operations. USB descriptor and tree output
were also split into focused source files.

The GPIO and USB work used subagents. Their implementation and Linux UAPI audit
results were integrated into the shared tree. The detailed USB audit is in
`agents/23-2026-08-02-usb-ktools-cli-report.md`.

## Commits

- `b6062eb libc: add getopt and getopt_long`
- `384c7e9 ktools: improve I2C command options`
- `a063ede ktools: improve GPIO command options`
- `5e4c379 ktools: improve MTD command options`
- `ad3019e ktools: improve PCI command options`
- `8e3683a ktools: improve USB command behavior`
- `75f65a6 tests: cover getopt and ktools option parsing`
- `239c144 docs: record USB CLI compatibility work`
- `70e81b9 build: ignore generated metadata`

Each functional group was isolated with a temporary stash, committed
separately, and followed by a clean-worktree check. Commit subjects are ASCII
English. Nothing was pushed.

## Verification

ARM64 verification before the history cleanup completed successfully:

- clean in-tree `make -j4 all` and `make device.dtb` passed;
- `user/ktools.elf` and `user/ktest.elf` linked;
- QEMU completed all driver and userspace tests;
- ktest reported `319 passed, 0 failed`;
- the guest reached normal PSCI poweroff.

ARM32 verification stayed in the repository output tree:

- `make ARCH=arm clean` passed;
- `make ARCH=arm -j4 all` and `make ARCH=arm device.dtb` passed;
- every new libc getopt test passed;
- the complete ktools multicall, help, permutation, and `--` integration test
  passed;
- all affected driver selftests reported zero failures.

The wider ARM32 userspace run reproduced only its documented baseline issues:
the `getdents64` listing check and extended-toolbox output check failed, then
the run reached the existing signal/sleep timeout. Neither failure is in the
new getopt or ktools paths.

After the history rewrite, a fresh in-tree ARM64 `make clean`, `make -j4 all`,
and `make device.dtb` passed again. `git diff --check` also passed.

## Generated Metadata History

Before rewriting any reference, a complete bundle was created and verified:

```text
.git/backups/pre-generated-metadata-purge-20260802.bundle
SHA-256 262fe9ae3918004d3f586ae3074278c66e1ce24a929b06073ea8593a7147e059
```

The bundle contains all seven pre-rewrite references and was accepted by
`git bundle verify`. `git filter-repo` then removed `commands.lst` and
`kernel.sym.cmd` from every local branch and the stash reference. Verification
showed:

- no path history from `git log --all`;
- no matching reachable object from `git rev-list --objects --all`;
- neither path is tracked by `git ls-files`;
- both root paths are ignored by `.gitignore`.

The build may regenerate these files locally, but they no longer appear in Git
status or reachable repository history. The independent bundle is the recovery
source for the pre-rewrite history.
