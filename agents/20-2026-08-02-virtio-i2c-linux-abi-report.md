# VirtIO I2C Linux ABI Report

Date: 2026-08-02

## Scope

This round compared the VirtIO I2C driver and the shared SMBus emulation path
with Linux mainline at `/mnt/linux-mainline`, especially
`drivers/i2c/busses/i2c-virtio.c` and `drivers/i2c/i2c-core-smbus.c`. The audit
focused on the functionality bitmap and the SMBus block and PEC operations
used by the new i2c-tools-compatible applets.

## Changes

- `kernel/drivers/virtio/i2c.c` now reports exactly
  `I2C_FUNC_I2C | I2C_FUNC_SMBUS_EMUL`, matching Linux virtio-i2c. This adds
  the previously missing SMBus block-write and PEC capability bits without
  claiming variable-length block reads.
- `kernel/drivers/i2c/smbus.c` now implements Linux-compatible SMBus PEC CRC-8
  generation and validation for write-only, read-only, and combined
  transactions. Invalid read PEC returns `EBADMSG`.
- SMBus block writes now use the Linux wire layout of command, count, payload,
  and optional PEC. The shared core also implements block reads and block
  process calls for a future adapter that advertises and implements
  `I2C_M_RECV_LEN`.
- Separate input and output buffers prevent a combined transfer's read data
  from aliasing its command buffer.
- Caller-supplied zero or greater-than-32 block lengths are rejected before
  transport submission, matching the validation at Linux mainline
  `drivers/i2c/i2c-core-smbus.c:570`.
- `kernel/drivers/virtio/aux-selftest.c` now checks the exact Linux
  functionality bitmap, the SMBus block-write wire image, fixed PEC vectors,
  bad-PEC rejection, zero-length rejection, and the absence of unsupported
  VirtIO block-read capability.

## Verification

The in-tree ARM64 incremental build passed:

```sh
make -j4 all
```

The focused ARM64 QEMU boot passed all new assertions:

```text
VirtIO auxiliary self test: 37 passed, 0 failed
ktest: 310 passed, 0 failed
Powering off
```

The final log is `/tmp/test1-virtio-i2c-abi-2.log`. `git diff --check` passed
for all three source files. The parent agent owns the centralized clean ARM64
and ARM32 in-tree builds, so this subagent did not switch the shared build
tree to ARM32.

## Remaining Limits

- VirtIO I2C still does not support SMBus block reads or block process calls
  because the VirtIO transport cannot implement the dynamic receive length
  expected by `I2C_M_RECV_LEN`. Linux mainline virtio-i2c has the same limit
  and does not advertise those two functionality bits.
- No current production adapter in this tree advertises
  `I2C_FUNC_SMBUS_READ_BLOCK_DATA`; the newly implemented receive-length core
  path is therefore available for future adapters but not exercised by real
  hardware in this round.

No commit or push was performed by this subagent.
