# Existing-container key source for encrypted userdata

Status: P4 interface freeze.  This document connects the existing QTEE
KeyMint and ICE drivers to P1 (software fscrypt) and P3 (dm-default-key)
without adding key generation, import, deletion, or upgrade paths.

## Container roles and paths

The source consumes only already-existing vold containers.  Each container
has a `version` byte, `keymaster_key_blob`, `secdiscardable`, and (when the
caller needs KeyMint decryption) `encrypted_key`. The provider resolves fixed
role paths. For DE it pins the mounted userdata root, verifies its F2FS root
inode and live GPT-backed dm binding to this source, then walks the fixed
directory components on that filesystem. Metadata uses its fixed read-only
partition URL. Native user 0 CE returns `ENOKEY` before IO or TEE.

| Role | Confirmed location | Availability |
| --- | --- | --- |
| metadata | `/metadata/vold/metadata_encryption/key` | `/metadata` F2FS, unencrypted container directory |
| system DE | `/data/unencrypted/key` | only after the metadata/default-key view exists |
| user 0 DE | `/data/misc/vold/user_keys/de/0` | only after the metadata/default-key view exists |
| user 0 CE | beneath `/data/misc/vold/user_keys/ce/0` | child name and authenticated state are not verified |

The KeyMint application ID is SHA-512 of the ASCII prefix
`Android secdiscardable SHA512` (29 bytes), 99 zero bytes, then the 16384-byte
`secdiscardable` file.  It is a lookup binding, not a key.

The guarded reader performs the read-only lookup of all four
container files. Metadata requires a read-only mount. On writable userdata the
caller pins a trusted container directory opened for reading and serializes
directory rotation. The reader resolves literal children, checks type, read
permission and filesystem, and holds VFS read guards on the selected inodes
through capture. Existing writers prevent capture. The upgrade marker is
checked before and after copying. Authentication still applies to the copied
bytes, including the ciphertext. No additional mount is needed.

## Frozen key material ABI

`include/kernel/storage/userdata-key.h` defines the P1/P3 boundary.

* Raw material is exactly 64 bytes and represents AES-256-XTS master key
  bytes for the software crypto path.
* Wrapped material is exactly 100 bytes, the HWKM v2 ephemeral storage-key
  size returned by the approved 0x311d conversion.
* ICE installation always selects AES-256-XTS, 4096-byte data units, and an
  8-byte DUN.
* A source can supply raw or wrapped material for one role.  A provider may
  not silently change the requested form.

The source never interprets a vold container as a raw key.  A successful
KeyMint GCM decrypt returns a 254-byte storage-key object; with
`wrappedkey_v0` that object is handed only to 0x311d.  The 100-byte result is
not converted into software key bytes.

## Software and wrapped paths

The raw path is used by P1's fscrypt master-key insertion and by P3's software
dm-default-key target when the provider supplies a validated 64-byte key.
The core exposes that material through `userdata_key_software_key()`.

The wrapped path is used only with a blk-crypto profile whose hardware
provider accepts `BLK_CRYPTO_KEY_TYPE_HW_WRAPPED`.  The core copies the
100-byte blob into a `blk_crypto_key` and reserves one fresh slot through
`userdata_key_ice_attach()`.  The slot is dropped before eviction; an eviction
error retains the key, poisons the source, and forbids a blind retry.

There is no wrapped-to-raw fallback.  A 100-byte wrapped key cannot be passed
to software XTS, and the ICE software-secret operation does not reconstruct
the original XTS key.  The production profile names `wrappedkey_v0`, so its
real metadata/DE/CE keys require ICE inline crypto.  The P0 software-first plan is
exercisable only with a provider that returns a validated raw key, such as the
QEMU fake; it does not remove that hardware dependency for the real device.

## One conversion per boot

The user approval permits exactly one 0x311d storage-key conversion per boot,
with no RPMB write other than that call's reviewed exception.  A wrapped
acquisition therefore consumes the boot's conversion budget.  The QTEE
provider and both conversion probes share one atomic claim immediately before
the conversion transport call. A failed conversion also consumes the claim.
The flag belongs to KeyMint itself. Registering a transport or creating a new
session or source cannot grant another conversion. Wire tests that require
independent conversions run in separate QEMU boots.

Native Provision requires raw keys. The QTEE provider returns `ENOTSUP`
for a raw DE request and `ENOKEY` for user 0 CE before any IO or TEE call.
Only the synthetic raw provider exercises successful DE/CE Provision.
The first proposed hardware run uses
metadata. Obtaining a DE
or CE wrapped key requires a separate boot and separate review/approval, or a
future reviewed protocol that proves a multi-key conversion is safe.

## Fail-closed state

Any provider error poisons the source permanently.  This includes
`KEY_REQUIRES_UPGRADE` (KeyMint status -62, returned as `EKEYREJECTED`),
rollback/usage-count characteristics, unknown TA/object results, malformed
KeyMint replies, a refused RPMB write or result read, wrong material form,
wrong key size, and any unexpected transport failure.  A poisoned source
returns `EROFS` before another provider or TEE call.  There is no fallback to
software crypto, no backup-container retry, and no ABORT retry loop.

`KEY_REQUIRES_UPGRADE` never causes an upgrade.  The only permitted ABORT is
the existing cleanup for an operation handle after a failure, and it is
attempted at most once while the session is healthy.

## Implemented pieces

* `kernel/drivers/storage/userdata-key.c` owns the source state machine,
  material validation, software-key access, and volatile ICE slot lifecycle.
* `kernel/drivers/soc/firmware/qcom-qtee/keymint-source.c` reads one
  role-specific container and drives the existing listener-protected
  CONFIGURE/CHARACTERISTICS/BEGIN/UPDATE/FINISH/0x311d chain.
* `keymint-input.c` uses the same guarded parser for metadata and both DE roles.
* `kernel/tests/drivers/userdata-key-selftest.c` uses a fake KeyMint and fake
  ICE profile to cover raw software delivery, wrapped ICE installation,
  one-conversion enforcement, upgrade/rollback/usage/unknown-TA/RPMB-write
  refusal, malformed output, programming failure, and eviction retention.

## Provision interface

P4 binds one key source to a caller-verified P3 default-key identity.  The
identity records the stable dm label, backing disk name, backing start, target
start, backing-relative target offset, sector size, DUN/IV base, wrapped-key
and skip flags, and the backing GPT unique GUID. Mapping length is not
part of the identity, because grow and shrink change it.  A different source
or a different identity cannot claim the same label.

Every Provision call re-reads P3's live default-key geometry and matches the
mounted dm disk by major, name, label, backing, backing start, target start,
offset, and the same crypto parameters and flags. It resolves the backing disk and requires the same GPT
unique GUID and start sector.  The live mapping length may grow or shrink, but
must fit inside the backing partition at its offset.  A same-label mapping
with different backing, GUID, start, or DUN/IV base is rejected before any key
is acquired.  Lookup does not depend on the dm disk sequence number, so
detach/rebind keeps the binding while a new superblock still receives the keys
anew.

`userdata_keys_provision_super(struct optical_super *super)` is the kernel
entry point used by P2c while it already holds the temporary F2FS mount and
exclusive claim.  It does not open a second mount.  It acquires the raw
system-DE and user-CE materials from the bound source and calls
`f2fs_fscrypt_key_add()` for each role with a derived 16-byte identifier.
The raw bytes are wiped immediately after the keyring call.  A CE failure
rolls back a newly added DE key.  Provisioning is keyed by the superblock,
not by the binding: every newly mounted superblock calls the F2FS helper
again.  Repeated calls on one loaded superblock rely on the helper returning
`EEXIST` for keys already in that superblock's keyring.

The ipcbus wrapper is `/kernel/userdata/Provision`, mode 0600 with an
additional uid-0 check.  Its request is a map containing
`mountpoint: "<absolute mounted F2FS path>"`.  It resolves that mount, checks
the F2FS driver and bound volume, and calls the same kernel entry point.  A
successful reply is `{"provisioned": 2}`.  Key bytes never enter the request
or reply, and userspace cannot select a role, identifier, or key container.

If the F2FS key-add helper is not linked in the current integration, the
kernel entry point returns `ENOTSUP` before acquiring a key.  This keeps the
P4 branch buildable before P2b is stacked; the final integration uses P2b's
`f2fs_fscrypt_key_add()` and `f2fs_fscrypt_key_remove()`.

## Hardware boundary

No real KeyMint, RPMB, ICE, or userdata operation is part of the QEMU test.
The exact first-boot call inventory and the unresolved firmware facts are in
`agents/userdata-keymint-tee-calls.md` of the task worktree.  Real execution
still requires Claude's review of that manifest and an exact image approval.
The user CE child container and authenticated-unlock state remain unverified;
an authentication-required error stops the source and never invokes
Gatekeeper or Weaver.
