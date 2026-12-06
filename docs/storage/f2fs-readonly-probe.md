# Read-only F2FS userdata probe

The `keymint-ro-metadata` continuation already supplies a wrapped-key view
through the UFS read-only firewall.  After that view mounts a clean F2FS image,
`f2fs_readonly_probe()` emits non-secret geometry and checkpoint records.  It
never writes, flushes, discards, or reports file data.

## QEMU synthetic-image test

The driver selftest uses an in-memory synthetic F2FS block device.  It contains
two identical superblocks, two valid checkpoint packs, SIT/NAT summary data, and
a small root inode.  The block device rejects every operation other than reads.
The test is included in the `all-kernel` QEMU case:

```sh
env -u QEMU_CPU AUX_SLOTS=20 aux-slot \
  env O=$PWD/build-agent2 ARCH=arm64 PREBUILT=1 PREBUILT_TEST_IMAGES=1 \
  TEST_FIXTURES=1 TEST_PROVIDERS=1 RUN_TEST_GROUPS=all-kernel \
  QEMU_ACCEL=tcg bash utils/run-tests.sh -k -q -j1
```

The selftest must report:

```text
F2FS read-only self test: 19 passed, 0 failed
```

The count can increase when unrelated checks are added, but this probe's
records are asserted by matching their stable prefixes.  The expected probe
record format is:

```text
metadata f2fs super feature=0x... encryption=fscrypt|none level=N qf_ino=A,B,C
metadata f2fs geometry block_count=N segment_count=N ckpt=N sit=N nat=N ssa=N main=N segs_per_sec=N section_count=N
metadata f2fs layout main_blkaddr=N ssa_blkaddr=N nat_blkaddr=N sit_blkaddr=N cp_blkaddr=N segment0_blkaddr=N
metadata f2fs checkpoint version=N ckpt_flags=0x... user_block_count=N valid_block_count=N valid_node_count=N free_segment_count=N
metadata f2fs super flags s_errors=<32 hexadecimal characters>
metadata f2fs super stop_reason=<64 hexadecimal characters>
```

`feature`, geometry, block addresses, checkpoint counters, quota inode numbers,
and the two fixed-size flag byte arrays are copied from the decoded on-disk
metadata.  The probe does not claim to identify Android's wrapped-key, cipher,
or dm-default-key parameters; those remain inputs from the Android-side plan.
