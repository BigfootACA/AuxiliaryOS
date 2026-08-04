# Procfs and PCI userspace migration report

## Scope

- Removed the dedicated `pci-proc` filesystem and its `/proc/bus/pci` mount.
- Added one `proc` virtual filesystem mounted at `/proc` after initramfs setup.
- Preserved Linux-compatible PCI configuration files, arbitrary-offset access,
  short reads and writes, bus naming, and `PCIIOC_CONTROLLER`.
- Added system nodes for command line, CPUs, filesystem types, memory, mounts,
  uptime, and version.
- Added dynamic `self` and numeric PID directories with `cmdline`, `comm`,
  `mountinfo`, `mounts`, `stat`, and `status`.
- Preserved real NUL-separated argv across process creation, fork, and exec so
  `/proc/<pid>/cmdline` does not substitute the process name.

## Concurrency and ABI work

- Proc text and PID listings are snapshotted per open file description.
- Task names, state, argv, and PID lists are copied under the scheduler lock.
- Generic proc offsets remain protected by the VFS position mutex while PCI
  offsets retain configuration-space range validation.
- `getdents64` now reports the child inode discovered during lookup.
- Short proc symlink reads use Linux truncation semantics.
- `/proc/filesystems` uses a filesystem-driver capability instead of a name
  allowlist to distinguish device-backed formats.

## Verification

- ARM64 in-tree build passed.
- The first KVM matrix found three initramfs selftest failures caused by an
  existing local change to the `/etc/motd` text. The selftest now verifies the
  motd symlink against its target and uses `/etc/passwd` as the stable archive
  content fixture.
- Final forced-KVM matrix:

  ```text
  PASS: 88 checks, 0 failures
  ```

- Final logs: `/tmp/kernel-tests.8BqzMD`.
- `git diff --check` passed.
- `commands.lst` and `kernel.sym.cmd` remain ignored and untracked.

## Collaboration

The procfs API audit subagent reviewed task lifetimes, offset locking, text
snapshot consistency, symlink truncation, PID enumeration, and PCI inode
identity. The high-risk findings were addressed before final verification.
