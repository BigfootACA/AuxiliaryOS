# Userdata encryption, write, and resize interface freeze

Status: P0 design.  This document freezes the interfaces needed by P1 to P3.
It keeps values that the production shell could not read explicitly
unverified.

The Android device currently mounts `/data` as F2FS on `dm-52` with
`inlinecrypt`, inline xattrs and directories, checkpoint merge, and a
no-barrier fsync mode.  The by-name userdata block device is `sda16`.  The
exact dm table, GPT geometry, DUN base, and per-directory policies still need
a privileged read-only collection.

## On-disk layers and ownership

The layers have separate keys and address spaces.

| Layer | Protects | Address input | Owner |
| --- | --- | --- | --- |
| dm-default-key | F2FS superblocks, checkpoints, NAT, SIT, SSA, nodes, directory entries, xattrs, and raw file blocks before fscrypt | mapped 512-byte sector plus `iv_offset` and `dun_start` | dm target and blk-crypto |
| fscrypt v2 | file contents, encrypted names, and encrypted symlink targets | inode number and logical data-unit index | filesystem and fscrypt |
| ICE/HWKM | execution of either layer's approved keyslot | keyslot, data-unit size, and DUN | block crypto provider |

The default-key layer must never encrypt a bio that already has an fscrypt
crypto context.  Conversely, a metadata bio without such a context must still
receive the default-key context.  A raw ciphertext copy is valid only when
both the logical DUN and the key remain unchanged.

## Frozen dm-default-key parameter ABI

The parser accepts one NUL-terminated, ASCII parameter string.  It has exactly
these six comma-separated fields, in this order, with no whitespace or unknown
fields.

```text
cipher=aes-256-xts,iv_offset=<u64>,sector_size=<power-of-two>,dun_start=<u64>,wrappedkey=<0|1>,skip=<0|1>
```

`sector_size` is 512, 1024, 2048, or 4096 bytes.  `iv_offset` and `dun_start`
are unsigned decimal or `0x` hexadecimal values and must fit in 64 bits.
The parser does not accept a key value.  Key material arrives through the
keyring and blk-crypto keyslot API, so a table dump can be parsed and logged
without copying a secret.  `wrappedkey=1` selects the existing wrapped-key
provider path.  `skip=1` enables the skip protocol below.  A missing,
duplicated, malformed, or out-of-order field is an error.

The target interprets a request's relative sector as

```text
dun = dun_start + (iv_offset + relative_sector) / (sector_size / 512)
```

The addition and division must be checked for overflow.  `iv_offset` and the
target start are fixed for the lifetime of a mapping.  P0 does not permit a
resize operation to move the userdata start or silently change either value.

The implementation entry point is `dm_default_key_parse_params()` in
`include/kernel/storage/device-mapper.h`.  It returns `EINVAL` for malformed
text, `ERANGE` for an overflowing number, and leaves the output unchanged on
failure.

## BIO skip-default-key protocol

`bio` carries an explicit `BIO_CRYPT_SKIP_DEFAULT_KEY` bit alongside its
`crypt_ctx`.  `fscrypt_bio_set_ctx()` records the owning inode while installing
the context; `bio_crypt_set_ctx()` alone cannot authorize the skip bit.  The
bit is metadata, not a request to bypass fscrypt.  The protocol is

1. F2FS asks fscrypt to prepare a file-data bio.  The fscrypt path installs the
   file key and logical-block DUN in `crypt_ctx`, then sets the skip bit.
2. The dm-default-key target checks the bit before it adds its metadata key.
   It forwards the existing context unchanged and records that the request
   was skipped.
3. A metadata bio has no fscrypt context and no skip bit.  The target adds its
   default-key context using the mapping DUN formula.
4. A bio with the skip bit but no valid fscrypt context is rejected with
   `EINVAL`.  A bio with both a skip bit and a second default-key context is
   rejected with `EEXIST`.
5. The bit is consumed at the first default-key target.  If a table has more
   than one default-key target, the second target sees a consumed marker and
   rejects the request instead of encrypting twice.

The marker is cleared only after the target has validated the context and
completed its split.  Flush and discard requests never carry the marker.
This protocol is required before wiring F2FS or ICE to dm.

The target is constructed with `dm_target_default_key()`.  A successful
constructor takes the caller's source-disk reference; after a successful
`dm_create()` the mapping owns it, and on failure the caller releases the
constructed target with `dm_target_destroy()`.  A raw-key target borrows the
caller's `blk_crypto_key`, which must remain valid until the mapping is
removed.  A wrapped-key target copies the 100-byte descriptor into a
kernel-owned object during construction, so the caller may zero its copy as
soon as construction returns.  The observed Android device's actual table and
key type remain unverified.  Each BIO vector must cover a whole mapped logical
block; fragmented vectors are rejected before any data is transferred.

### Wrapped-key keyslots and poison terminal state

Every wrapped-key request acquires a reference on the backing profile's
keyslot for the duration of the request and releases it when the request
completes.  The mapping itself holds the key descriptor, not a permanent
keyslot reference, so a skipped or raw-view BIO never waits for a reserved
slot owned by a mapping.

Normal removal and `dm_default_key_detach()` quiesce the device first.  They
wait until every request reference has left, call the provider `keyslot_evict`
exactly once, and only then unregister the disk and release the key copy.  A
successful Detach transfers the kernel-owned wrapped-key copy to the binding;
`dm_default_key_binding_close()` erases and frees it.  A raw-key binding still
refers to the caller's key and the caller keeps ownership.

A provider program or evict failure is a terminal state, not a retryable
condition:

* The profile is poisoned with the original provider errno.  Every later
  provider entry point for that profile, including a fresh reservation,
  acquire, evict, reprogram, wrapped import/generate/prepare, software-secret
  derivation, and profile destruction, returns that same errno without calling
  the provider again.
* The mapping stays registered, keeps its backing reference and remains
  visible through `dm_default_key_states()` and the ipcbus `Inspect` view, so
  the failure is diagnosable.  `dm_remove()` and Detach must not unregister the
  disk, drop the identity, or free the mapping before eviction succeeds.
* Every later `dm_remove()` or Detach on that mapping returns the same poison
  errno.  A failed Detach leaves the caller's binding untouched: a binding
  that was zero before the call stays all-zero, and no key pointer or handle is
  published.
* The isolated key copies in the mapping and in the failed slot are retained
  and are not erased.  The hardware state is unknown, so neither copy may be
  reused, reprogrammed, or freed.  Both remain until the device reboots.

The upper layer must treat this errno as `shrink.write_policy`/`shrink.key_verify`
class failure, stop the S4/S10 flow, and require a reboot before opening or
programming metadata again.  A poisoned profile never becomes usable through
Rebind or a second Detach.

`dm_default_key_resize()` changes the tail of a single-target default-key
mapping in 512-byte sectors.  The caller must quiesce I/O and coordinate the
backing device and filesystem; an active request returns `EBUSY`.  The target
start, backing offset, IV offset and DUN base stay fixed.  The new length must
be data-unit aligned and within the current backing capacity and DUN range.
AES-XTS provides no authentication, so a wrong key or a different valid DUN
does not produce an I/O error; consumers must validate the resulting data.

For partition replacement, unmount and quiesce the filesystem, then call
`dm_default_key_detach()` to unregister the mapping and release the backing
reference.  On success it returns a binding containing the original target,
backing start, whole-disk identity, IV and DUN parameters, plus the
kernel-owned wrapped key (or the caller's raw key pointer).  On failure it
leaves the binding untouched.  After changing GPT and rescanning,
`dm_default_key_rebind()` checks those values against the new partition and the
caller's expected parameters before creating a new mapping.  It accepts a new
length within the new partition and consumes the new backing reference only on
success.  Failed attempts leave the binding and reference with the caller.  A
detached disk pointer must not be used after a new mapping is created, since
mapped-device slots may be reused.

The root-only ipcbus object `/kernel/storage/default-key` exposes `State`
and `Inspect` as arrays of mappings, including backing disk name and start,
target start, length, offset, IV offset, DUN base, data-unit size, and detached
state.  Its root-only `Changed` channel reports a `State` update.  All sector
positions and lengths are in 512-byte sectors.  The methods take maps:

* `Inspect`: an empty map.
* `Detach`: `name` is the mapped disk name.  It returns `handle`, a lease
  which keeps the binding and caller-owned key available while detached.
* `Rebind`: `handle`, new `backing` disk name, `start`, `length`, `offset`,
  `iv_offset`, and `dun_start`.  It returns the handle on success; inspect the
  new state for the mapped disk name.  A failed rebind retains the lease.
* `Resize`: mapped disk `name` and new `length`.

Only root can inspect, subscribe, or call these methods.  The caller must
unmount and quiesce before detach, hold the partition transaction lock through
the GPT change and rescan, and keep the original key object alive through
successful rebind.  Lease handles are unique during a boot and
are invalid after a successful rebind.  No key bytes cross ipcbus.

## fscrypt v2 ABI

The wire layouts are the Linux layouts implemented by
`kernel/fs/crypto/context.c` and `include/kernel/fs/fscrypt.h`.

* A v2 policy is 24 bytes.  It contains version 2, contents mode,
  filenames mode, flags, `log2_data_unit_size`, three reserved bytes, and a
  16-byte master-key identifier.
* A v2 inode context is the 24-byte policy payload followed by a 16-byte
  nonce, for 40 bytes total.  The nonce is unique to the inode and is written
  before the inode becomes visible.
* Android fstab history names AES-256-XTS contents, AES-256-CTS filenames,
  v2, inlinecrypt optimization, and wrapped-key v0.  The running device's
  actual flags and identifiers remain unverified until a privileged xattr or
  ioctl read is available.
* `IV_INO_LBLK_64` uses the stable inode number and logical data-unit index
  to form a 64-bit DUN.  `IV_INO_LBLK_32` uses the hashed inode form and is
  limited to a 32-bit data-unit index.  The policy checker must reject an
  incompatible block size, page size, inode width, or DUN width.
* The master-key identifier is a lookup handle.  It is never treated as key
  bytes.  Key derivation and keyring insertion happen in the key lifecycle
  below.

For v2 software keys, the KDF is HKDF-SHA512 as specified by Linux
`fs/crypto/hkdf.c`.  HKDF-Extract uses the master key with the all-zero
512-bit salt.  HKDF-Expand prefixes each application-specific info string
with one context byte.  The relevant contexts are per-file encryption key
with the inode nonce, IV_INO_LBLK_64 or IV_INO_LBLK_32 key with mode number
and filesystem UUID, and directory-hash key with the inode nonce.  The
derived output is exactly the cipher key size and is zeroed after keyslot
programming.  Hardware-wrapped keys use the provider's software-secret
derivation before these same context labels are applied.  Linux references
are `fs/crypto/keysetup.c`, `fs/crypto/keysetup_v1.c`, and
`fs/crypto/fscrypt_private.h`.

Linux references are `/mnt/remote/linux-mainline/fs/crypto/policy.c` for
geometry and flag validation, `fs/crypto/crypto.c` for IV construction, and
`fs/crypto/block.c` for assigning a DUN to an inline-crypto bio.  The current
AuxiliaryOS decoder intentionally performs framing only.  Its support checker
must run before any filesystem mount.

## F2FS feature allowlist

P2 starts with a conservative allowlist.  A feature outside it causes a
read-only probe result or a mount refusal, according to the caller's mode.

Allowed for the first writable profile

* clean checkpoint with valid CRC and a valid root inode
* 4 KiB blocks and sections aligned to the resize target
* `extra_attr`, `flexible_inline_xattr`, inline data, inline dentries, ACL,
  user xattrs, and quota metadata when their write paths are enabled
* `inlinecrypt` with the fscrypt policy checks above
* uncompressed files only
* `checkpoint=fs`, normal checkpoint merge, and a supported fsync mode

The first profile rejects compression, encrypted root directories, unknown
checkpoint flags, dirty or orphan-recovery states, unsupported NAT or SIT
layouts, and any feature for which the writer cannot update its checksum and
summary metadata.  The current tree can read LZ4 in a bounded probe, but it
does not have a complete compressed write path.  `compress_mode=user` seen in
older Android fstab material therefore remains outside P2 until a writer exists.

The allowlist is checked from the superblock and checkpoint before a writable
mount.  It is a data description that must be kept per feature in initdata or
the filesystem metadata parser rather than as a growing format switch.

## Key lifecycle

1. Read existing metadata, DE, and CE containers through regular files.  Save
   only names, sizes, and non-secret hashes in diagnostics.
2. Authenticate an existing container through the approved KeyMint decrypt
   operation.  Generation, import, delete, upgrade, and rollback operations
   are outside P0.
3. Convert the accepted storage result to an ephemeral wrapped key only when
   the device-specific protocol proves that it is RAM-only for this boot.
4. Put the resulting key into a volatile keyring entry identified by the
   fscrypt master-key identifier.  Derive per-file keys with the Linux fscrypt
   KDF and keep the master material out of logs and persistent storage.
5. Prepare and program an ICE keyslot with the key type, data-unit size, and
   DUN range.  Bind the slot to the mapping owner and reject a conflicting
   owner or geometry.
6. On unmount, error, or shutdown, quiesce I/O, evict the slot, zero transient
   buffers, and remove the volatile keyring references.  An eviction failure
   poisons the owner and prevents a blind retry.

The Android reference records identify rollback-resistant KeyMint characteristics and
therefore do not prove that a finish or conversion call is safe.  P4 must keep
the device read-only until a matching TA audit is complete.

## Resize state machine and recovery

The transaction keeps the userdata start LBA, dm `iv_offset`, and DUN base
fixed.  Only a section-aligned tail may change.

```text
OLD -> GPT_GROWN -> FS_RESIZED -> VERIFIED
OLD <- GPT_GROWN                 (GPT rollback)
GPT_GROWN <- FS_RESIZED          (filesystem rollback or isolation)
```

`OLD` means GPT, dm length, and F2FS `block_count` agree.  `GPT_GROWN` means
both GPT copies and entry arrays have been checked, while F2FS still uses its
old block count.  `FS_RESIZED` means dm length and F2FS superblock,
checkpoint, NAT, SIT, SSA, and fsck results agree.  `VERIFIED` additionally
means a read-only remount and Android vold/fs_mgr checks passed.

Expansion commits GPT first, verifies both copies, extends dm, then extends
F2FS and writes a checkpoint.  A power cut after GPT only is safe because the
old F2FS block count remains in use.  A filesystem size larger than GPT is an
inconsistent state and must refuse mount until GPT is restored or repaired.

Shrink leaves GPT at its old size while F2FS performs offline GC and a clean
checkpoint.  It then fscks and read-only mounts the smaller filesystem, shrinks
the dm length, and finally commits the shorter GPT entry.  The kernel resize
constraints from `/mnt/remote/linux-mainline/fs/f2fs/gc.c` require clean
checkpoint state, no disabled-checkpoint mode, section alignment, and enough
free and reserved blocks.  A failed checkpoint or rollback returns `EUCLEAN`
and isolates the device.

Every stage stores a small transaction record with old and new sizes, GPT
header and entry CRCs, F2FS checkpoint version, dm parameters, and a stage
tag.  It never stores keys.  Recovery chooses `OLD` for an uncommitted
transaction, accepts `GPT_GROWN` with the old filesystem size, and refuses a
new filesystem size with an old GPT until a checked rollback succeeds.

## Parallel implementation boundaries

### P1: software fscrypt with ext4

P1 owns policy and context lookup, keyring and KDF, inode nonce creation,
filename CTS, symlink encryption, file-content XTS, and the fscrypt bio
context.  It uses ext4's existing write, truncate, directory, and fsync
operations.  It does not own F2FS segment management, dm-default-key, or ICE.
P1 depends on the policy/context fixtures and the skip-bit definition.

### P2: writable F2FS

P2 owns page cache writeback, node and data mapping, segment allocation, NAT,
SIT, SSA, checkpoint, orphan and roll-forward recovery, directories, xattrs,
ACL, fsync, and the feature allowlist.  It consumes P1's fscrypt context and
bio protocol.  P2 first runs with raw software keys and no compression.

### P3: dm-default-key and ICE

P3 owns the parameter parser, target mapping, DUN formula, skip-bit handling,
default-key metadata bios, keyslot lifetime, and a fake ICE backend for QEMU.
It consumes P1's fscrypt bio contexts and P2's metadata I/O.  P3 does not
implement KeyMint or modify Android key containers.

The shared fixture generator and fail-closed tests are the contract between
all three stages.  They contain public synthetic identifiers and non-secret
keys only.

## Synthetic verification

`utils/userdata-rw-fixture.py` emits a deterministic fixture containing a v2
policy frame, a v2 context frame, and the frozen dm parameter string.  It can
also emit malformed variants for tests.  The kernel selftests cover exact
policy/context framing and the dm parser rejects malformed, duplicate,
missing, out-of-order, overflowing, and unsupported values.  QEMU validation
must run the fixture and confirm that every malformed case fails before any
keyslot or filesystem operation.
