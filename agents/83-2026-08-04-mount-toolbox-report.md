# Mount toolbox applets report

Date: 2026-08-04

## Outcome

This round added the util-linux style `mount`, `umount`, and `mountpoint`
applets and the coreutils style `df` applet to the single toolbox ELF.  Their
initramfs and kifs links, complete host-help-derived option descriptions,
arbitrary-position option parsing, long options, and `--` handling are wired
into the existing toolbox framework.

The command implementation is backed by the Linux ABI work described in
`agents/82-2026-08-04-mount-statfs-abi-report.md`: `mount(2)`, `umount2(2)`,
`statfs(2)`, `fstatfs(2)`, `sync(2)`, `statmount(2)`, and `listmount(2)`.
Mount enumeration first uses `listmount`/`statmount` and falls back to Linux
`/proc/self/mountinfo` when those syscalls are unavailable.

## Implemented command behavior

- `mount` lists and filters current mounts, performs tmpfs/FAT/ext mounts,
  probes FAT and ext signatures for `auto`, reads alternate fstab files,
  implements `-a`, `-O`, `noauto`, `nofail`, type filtering, dry-run,
  verbosity, read-only/read-write generic flags, target prefixes,
  `X-mount.mkdir`, and `--onlyonce`.  `mount -a` skips swap entries and uses
  the duplicate check by default.  `vfat` and `msdos` are normalized to the
  registered `fat` driver in both the applet and raw syscall path.
- `umount` resolves source or target operands, supports all-target and
  recursive selection, type filtering, dry-run, quiet/verbose output, and
  processes child mountpoints before their parents.
- `mountpoint` uses mount IDs rather than only comparing device numbers, so
  same-device bind-like mount boundaries can still be recognized.  It also
  implements quiet mode, no-follow path handling, filesystem device output,
  and block-device output with util-linux compatible exit status 32 for a
  non-mountpoint.
- `df` maps each explicit file to its deepest containing mount and implements
  all host help options: pseudo/duplicate inclusion, block-size and environment
  scaling, 1024/1000 human output, inode output, local/type filters, sync,
  POSIX one-line output, filesystem types, custom `--output` fields, and a
  grand total.  Human-readable zero values are emitted as `0`, matching GNU
  `df`, rather than as `0B`.
- `df` emits no header when every explicit file fails, and `mountpoint -d`
  and `-x` now follow util-linux last-option-wins behavior.

## Semantic corrections

The VFS now enforces read-only mounts across create, write, truncate, remove,
rename, link, and node creation; it also enforces `nodev`, `noexec`, and
`nosymfollow`.  `nosuid`, `noatime`, and `nodiratime` are inherent because
this kernel has no set-ID transition or access-time updates.

The mount syscall does not silently accept policies it cannot enforce.
Synchronous/directory-synchronous writes, relatime/strictatime/lazytime,
remount/bind/move/propagation operations, and unimplemented filesystem option
strings return `EOPNOTSUPP`.  Unknown flag bits still return `EINVAL`.

## Regression coverage

`user/ktest/main.c` now checks:

- complete help markers for all four commands;
- long options after operands and an explicit `--` boundary;
- a real tmpfs mount, mountpoint detection and device output, selected `df`
  fields, verbose unmount, and the non-mountpoint exit status;
- `--onlyonce` rejecting an already-mounted source/target pair even in a
  dry-run;
- alternate-fstab `mount -a` dry-run behavior;
- FAT16 and ext superblock signature probing;
- read-only mount enforcement and `statfs` flag reporting;
- explicit `EOPNOTSUPP` for unenforced mount policies and filesystem-specific
  option strings.

## Validation

- Host `mount --help`, `umount --help`, `mountpoint --help`, and `df --help`
  were reviewed against the applet help and parser tables.
- `git diff --check`: passed.
- AArch64 `user/toolbox.elf`: linked successfully.
- Complete AArch64 and ARM Cortex-A7 EABI in-tree O2/LTO=0 builds passed.
- `nm` confirms all four applet entry points and the seven required libc
  syscall wrappers are present in `user/toolbox.elf`.
- The final QEMU matrix passed `84 checks, 0 failures`; toolbox regressions
  are included in the `587 passed, 0 failed` userspace total.
- `commands.lst` and `kernel.sym.cmd` are absent from both `git ls-files` and
  the reachable `--all` history queried by path.  Build-directory generated
  instances remain ignored build artifacts only.

## Explicit limitations

The kernel has no mount namespaces, ID-mapped mounts, propagation trees,
bind/move/remount implementation, loop-device setup, label/UUID device index,
or mount helper execution.  The applets therefore cannot implement namespace,
ID-map, label/UUID, bind/move/propagation, loop detach, forced/lazy unmount,
remount-read-only or umount fstab-option-filter behavior.
These requests fail explicitly instead of being silently ignored.
