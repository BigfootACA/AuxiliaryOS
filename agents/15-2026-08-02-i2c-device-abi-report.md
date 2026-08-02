# I2C Device ABI Round Report

Date: 2026-08-02

## Scope

This round completed the kernel interface required by the ktools I2C applets.
It exposes every registered adapter as a Linux-compatible `/dev/i2c-N`
character device using major 89 on both ARM32 and ARM64.

The implementation supports raw read and write transactions, `I2C_RDWR`,
SMBus quick, byte, byte-data, word-data, process-call and I2C-block operations,
adapter capability queries, slave selection, ten-bit and PEC configuration,
and the Linux retry and timeout controls.

The generic file layer gained optional direct user-buffer read and write
callbacks. I2C uses these callbacks so one userspace syscall remains one bus
transaction, including transfers larger than the generic 512-byte syscall
bounce buffer. Linux's 8192-byte raw transfer limit is retained.

VirtIO-I2C removal now invalidates the device node and transport before the
adapter allocation is released. Open descriptors remain valid objects but
return `ENODEV`; the allocation is freed when the last descriptor closes.

## Tests

An in-tree clean ARM64 build passed with `make clean && make -j4 all`.

The final ARM64 QEMU driver boot passed all relevant suites:

- VirtIO auxiliary selftest: 30 passed, 0 failed.
- Userspace ktest: 262 passed, 0 failed.
- The guest completed `poweroff_after_test` normally.

The first final-review boot rejected a synthetic VirtIO-I2C device that lacked
the mandatory zero-length-request feature. That exposed a pre-existing VirtIO
core bug where a later non-matching driver could overwrite a probe error and
leave the failed stack device registered. `922c5ab` now stops at the matching
probe error and rolls the device registration back; the rerun passed.

An in-tree clean ARM32 build passed with `make clean && make ARCH=arm -j4 all`.
All I2C userspace ABI tests passed on ARM32, including nested ioctl pointers,
SMBus operations, the 600-byte single transaction, the 8192-byte truncation,
failed-read buffer handling, `I2C_M_RECV_LEN` validation and partial-completion
copyback. The ARM32 VirtIO auxiliary selftest also passed 30/0.

After those checks, ARM32 reproduced the previously documented unrelated
`getdents64` and toolbox output failures and stalled after its catchable
SIGSEGV test. The QEMU run was stopped at that known point; no I2C test failed.

`git diff --check` passed before submission.

## Commits

- `dcb41a8 fs: add direct user-buffer I/O callbacks`
- `922c5ab virtio: roll back devices after probe failure`
- `aefb999 i2c: emulate Linux SMBus transactions`
- `4635ba4 i2c: add Linux adapter device operations`
- `7df4bb5 i2c: publish Linux adapter character devices`
- `14547d0 i2c: test adapter device edge cases`
- `048d4c7 virtio: match Linux I2C completion semantics`
- `54a8057 tests: cover the Linux I2C device ABI`

All commit messages are ASCII English. The remaining work was temporarily
stashed after each functional commit so the worktree could be checked clean
before the next group was restored.

The original oversized `c6f01d3` source commit and `eb9f5bf` report commit were
rewritten into the series above. Before resetting the branch, the exact old
tip was saved as `backup/pre-i2c-resplit-20260802` at `eb9f5bf`. No push was
performed.

## Next Work

The next ktools slice can implement the userspace I2C applets against this ABI:
`i2cdetect`, `i2cdump`, `i2cget`, `i2cset`, `i2ctransfer`, and `eeprog`.
