# Qualcomm ICE hardware-wrapped metadata keys

This design uses the Qualcomm Inline Crypto Engine (ICE) in HWKM mode for a
read-only metadata probe. The storage key remains owned by Android KeyMint. The
kernel receives only the authenticated result of an existing key blob operation
and a short-lived, ephemerally wrapped key.

The base already contains Qualcomm ICE, UFS crypto and the KeyMint CBOR
client. The design follows Linux 7.3's `drivers/soc/qcom/ice.c`,
`drivers/ufs/host/ufs-qcom.c` and `include/linux/blk-crypto-profile.h`.

## Flow

1. The client reads the existing metadata key files through a read-only
   filesystem. It opens the existing KeyMint object without registering an
   RPMB listener and sends `BEGIN`, one `UPDATE`, and `FINISH`. A request for
   a listener ends the session without physical I/O.
2. After `FINISH` authenticates the metadata key, KeyMint `CONVERT` is sent with
   the authenticated plaintext storage-key material. Its result is accepted
   only as a 100-byte ephemeral wrapped key. The result is passed to the
   storage continuation in memory and is never persisted.
3. The continuation initializes a `blk_crypto_key` with AES-256-XTS, a 4096-byte
   data unit, an eight-byte DUN, and `BLK_CRYPTO_KEY_TYPE_HW_WRAPPED`. The UFS
   profile programs this key into ICE slot zero through `qcom_ice_program_key`.
4. A read-only block view assigns DUN zero to the first 4096-byte unit. The
   first two userdata reads therefore exercise ICE decryption. The probe checks
   both f2fs superblock magic values without mounting userdata.
5. Once all requests have completed, the keyslot is evicted through the block
   profile and UFS. ICE disables the slot configuration before issuing the
   secure clear call. The view and every key-bearing object are then wiped.

The regular block profile exposes `derive_sw_secret` for a caller that has an
ephemeral wrapped key. The secret is returned in a caller-owned 32-byte buffer
and is cleared by the caller after use. `prepare_key` can rewrap an existing ICE
long-term key in memory when SCM supports it. The KeyMint blob uses the separate
KeyMint conversion described above.

## SCM calls and ICE programming

ICE HWKM v2 uses the Qualcomm SCM ES service. `CONFIG_SET_ICE_KEY_V2` receives
the translated HWKM slot and a 100-byte wrapped key through a shared, aligned
buffer. The buffer is synchronized for the device, revoked after the call, and
zeroed before release. `CLEAR_ICE_KEY` removes the key after the ICE crypto
configuration register is disabled. The ICE driver translates the logical block
crypto slot to the HWKM slot, validates the HWKM version and BIST state, and
rejects a retained shared-memory bridge because its secret cannot be safely
reclaimed.

`DERIVE_SW_SECRET` (ES7) receives an ephemeral wrapped key through a temporary SCM
buffer and returns exactly 32 bytes. The SCM layer validates address width,
rounds the input span for DMA, synchronizes both directions, and clears all
shared memory on every exit. Invalid authenticated key material is reported as
`EBADMSG`. `PREPARE_ICE_KEY` (ES9) has read-only input and separate output.
HWKM discovery requires ES5, ES6 and ES7. There are no generate or import
operations in the block profile.

The ICE provider accepts mainline `qcom,ice` references and the downstream
`ufs-qcom-crypto` reference. An inline resource named `ice` is also supported.
Clock and register resource resolution remain in the shared ICE driver.

The legacy raw-key path remains separate from HWKM mode. A profile in HWKM mode
advertises only hardware-wrapped keys and never sends a raw key to SCM.

## Interfaces with dm-default-key and fscrypt

A future `dm-default-key` target can create a `blk_crypto_key` from the
ephemeral continuation and attach the key to each bio with DUN equal to the
4096-byte metadata unit index. The target must hold the key until all bios drain,
then call keyslot eviction before releasing its view. It must preserve the
partition start so shrinking does not renumber existing DUNs.

`fscrypt` continues to own file and directory policies. Its FBE v2 content IVs
are derived from inode and logical-block information, so moving encrypted file
ciphertext through the decrypted metadata view does not require a CE key. The
ICE key protects the metadata block device mapping. fscrypt policy and key
objects are not modified by this flow.

## Lifetime and clearing

The KeyMint input blob, application ID, encrypted metadata bytes, CBOR request
and response, authenticated plaintext, operation handle, converted wrapped key,
`blk_crypto_key`, and SCM shared buffers are private to one operation. Each is
cleared as soon as its stage completes. On failure the metadata query stops
sending KeyMint commands. It may release its volatile QTEE object handles if
the transport is healthy. Ambiguous transport completion retains the shared
buffers to avoid freeing memory still owned by firmware.

A successful probe always follows this order: finish all reads, drop the
keyslot reference, evict the ICE slot, destroy the read-only view, and clear the
private key state. An eviction or bridge revocation failure leaves the
associated state retained and the error visible to the operator. Only status,
slot, DUN and audit counters are logged.

## Read-only hardware verification

1. Use the read-only boot image and verify the expected userdata and metadata
   partition identity before starting. Select `qcom_ice.use_wrapped_keys=1`,
   `qcom_ufs.readonly=1`, `qcom_qtee.binding=none` and
   `qcom_qtee.query=keymint-ro-metadata`. This mode requires firmware that
   already provides access to KeyMint and can process the blob without RPMB
   access. Stop if firmware requests a listener, initialization or a blob
   upgrade.
2. Authenticate the existing metadata blob with KeyMint `BEGIN`, `UPDATE`, and
   `FINISH`, convert it to the ephemeral wrapped form, and program ICE slot zero.
3. Check that the two decrypted 4096-byte units at DUN 0 and 1 have the little
   endian value `0xf2f52010` at byte offset 1024 within each unit. The log
   reports only the result. A read or magic failure proceeds directly to
   cleanup.
4. Check that ICE cleared the slot and that the UFS audit reports matching
   queued, issued and completed counts, one program and one clear, and zero
   writes, unmap and sync commands. Stop after that audit.
