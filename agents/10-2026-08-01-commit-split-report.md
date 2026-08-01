# Work report: split driver commit

Date: 2026-08-01

## Request

Split the oversized driver commit into reviewable functional commits, back up
the original history before rewriting it, test the rewritten result, and do
not push.

## Backup

The original commit is preserved by this local branch:

```
backup/pre-split-877456b -> 877456b7a6129b6539303114d3d37a5375919f5a
```

The backup was created and verified before `master` was reset. Keep it until
the rewritten history has been reviewed and accepted.

## Rewritten commits

Old commit:

```
877456b drivers: add core subsystems and virtio support
```

Replacement series, oldest first:

```
8538f54 task: add sleepable synchronization primitives
5fd0fe0 of: add phandle and interrupt parsing
3eda783 drivers: add direct DMA and harden probing
a7c0f00 clk: add consumer clock framework
e744c63 regulator: add provider and consumer framework
dac3892 gpio: add pinctrl and PL061 support
4204d23 i2c: add adapter and SMBus support
aa0211c block: add request queues and disk support
d320b6d mtd: add partition and CFI flash support
a6278fe pci: add ECAM enumeration and interrupt routing
d25d806 virtio: add modern MMIO and PCI block support
c7a707d drivers: add QEMU platform device support
83dfba6 drivers: integrate subsystems into boot tests
```

`master` now ends at `83dfba6`.

## Equivalence checks

The original and rewritten histories produce the same Git tree:

```
backup/pre-split-877456b^{tree} = 64b3d8d724c9014253213a4349b11ca3bedd221a
HEAD^{tree}                     = 64b3d8d724c9014253213a4349b11ca3bedd221a
```

`git diff backup/pre-split-877456b HEAD` is empty. Every replacement commit
also passed `git diff-tree --check` against its parent.

## Verification

- `make -j4`: passed.
- `bash -n utils/run-tests.sh`: passed.
- `git diff --check`: passed.
- `utils/run-tests.sh -q -k`: `PASS: 80 checks, 0 failures`.
- Full-test logs: `/tmp/kernel-tests.2i7KbD`.
- SMP 4 and UEFI both reported MM 247/0, FS 173/0, scheduler 55/0,
  userspace 213/0, VirtIO and PMU success, and `Powering off`.

## Preserved worktree state

The pre-existing user changes in the ARM64 hypervisor, memory mapping, signal,
and errno files remain unstaged and uncommitted. The generated `commands.lst`
and `kernel.sym.cmd` changes also remain uncommitted. The `agents/` directory,
including this report, remains outside the source commit series.

No push was performed.
