# Read-only F2FS userdata probe

The `keymint-ro-metadata` continuation already supplies a wrapped-key view
through the UFS read-only firewall.  After that view mounts a clean F2FS image,
`f2fs_readonly_probe()` emits non-secret geometry and checkpoint records.  It
never writes, flushes, discards, or reports file data.
This is a boot-time continuation only; its records stay in the kernel log and
are not exposed through a new userspace IPC interface.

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

The focused acceptance run selects `driver_selftest=f2fs-readonly`; it does not
select the FUSE group because this change does not touch the FUSE path.

The selftest must report:

```text
F2FS read-only self test: 52 passed, 0 failed
```

The count can increase when unrelated checks are added.  The selftest captures
the probe records and asserts each documented line and fixture value, including
the root name, counters, geometry and rejection reasons.  The expected probe
record format is:

```text
metadata f2fs super feature=0x... encryption=fscrypt|none level=N qf_ino=A,B,C
metadata f2fs geometry block_count=N segment_count=N ckpt=N sit=N nat=N ssa=N main=N segs_per_sec=N section_count=N
metadata f2fs layout main_blkaddr=N ssa_blkaddr=N nat_blkaddr=N sit_blkaddr=N cp_blkaddr=N segment0_blkaddr=N
metadata f2fs checkpoint version=N ckpt_flags=0x... user_block_count=N valid_block_count=N valid_node_count=N free_segment_count=N
metadata f2fs counters s_errors=<32 hexadecimal characters>
metadata f2fs counters s_stop_reason=<64 hexadecimal characters>
```

`feature`, geometry, block addresses, checkpoint counters, quota inode numbers,
and the two fixed-size counter byte arrays are copied from the decoded on-disk
metadata.  `s_errors` and `s_stop_reason` are 8-bit saturating counters, not
flag-byte arrays; a non-zero value is unclean and fails the strict probe.
The final clean tip build and suite evidence is recorded in
`agents/2026-11-26-round001-wp1a-build-clean-tip.log` and
`agents/2026-11-25-round006-wp1a-suite52-r3-final7.log`.
The regular read-only path accepts all known format features that this driver
can parse, including compression, so existing populated images remain
mountable. The strict shrink probe uses a separate metadata-safe allowlist
that accepts features which do not alter block-pointer
metadata: `ENCRYPT`, `EXTRA_ATTR`, `INODE_CHKSUM`,
`FLEXIBLE_INLINE_XATTR`, `INODE_CRTIME`, `LOST_FOUND`, `VERITY`,
`SB_CHKSUM`, `CASEFOLD`, `PRJQUOTA`, and `QUOTA_INO`.  Compression remains
unsafe until raw block moves preserve its markers; read-only, zoned,
device-alias and packed-SSA features are rejected.
An unsafe checkpoint feature is any checkpoint flag outside the supported
`UMOUNT`, `COMPACT_SUM`, `FASTBOOT`, `NAT_BITS`, and `LARGE_NAT_BITMAP`
set, including orphan, error, fsck, quota-needs-fsck, resize and disabled.
The probe does not claim to identify Android's wrapped-key, cipher, or
dm-default-key parameters; those remain inputs from the Android-side plan.
