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
and is cleared by the caller after use. The KeyMint metadata flow supplies
the ephemeral key through the authenticated conversion above.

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
`EBADMSG`. HWKM discovery requires ES5, ES6 and ES7. Only KeyMint converts
metadata blobs. The ICE profile exposes program, derive and evict.

The ICE provider accepts mainline `qcom,ice` references and the downstream
`ufs-qcom-crypto` reference. An inline resource named `ice` is also supported.
Clock and register resource resolution remain in the shared ICE driver.

ICE advertises hardware-wrapped keys only in HWKM mode. Other ICE instances
advertise no inline crypto key types. An ICE request for a raw key fails with
`ENOTSUP` before SCM dispatch.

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
cleared as soon as its stage completes. The client scrubs both shared DMA
buffers after a terminal firmware reply, including a reply that fails message
decoding. It synchronizes the zeroes to DMA only after that reply. A transport
error or an uncompleted callback leaves ownership uncertain. The client wipes
private scratch, retains both DMA allocations and stops further calls. It
releases volatile QTEE object handles only while the session is healthy.

The metadata probe is the only application query. It requires a private
session that refuses listeners. The client has no `CONFIGURE`,
`CHARACTERISTICS`, or RPMB registration path.

A successful probe always follows this order: finish all reads, drop the
keyslot reference, evict the ICE slot, destroy the read-only view, and clear the
private key state. An eviction failure stops the UFS firewall, keeps the
slot unavailable and does not increment the successful clear count. An eviction
or bridge revocation failure keeps the associated state retained. Only status,
slot, DUN and audit counters are logged.

## Read-only hardware verification

1. Record the active firmware slot and identify the loaded KeyMint TA through
   the vendor's measured-boot record or authenticated firmware inventory. Match
   its digest to the reviewed, signed firmware package for that slot, including
   all TA segments if the image is split. Confirm that the package's build
   manifest excludes `S2D_SUPPORT` and that `get_s2d_support_prop()` returns
   zero in that build. In the reference firmware, `aes_export_hwkm()` can call
   `store_fbe_seed_in_rpmb()` when S2D is enabled. The TA name and QTEE object
   ID do not identify the binary. Leave the query disabled if the loaded digest
   or its build policy cannot be verified.
2. Obtain the GPT identities from the device in a read-only Linux environment.
   Use `lsblk -rp -o NAME,PKNAME,HCTL,PTTYPE,PARTLABEL,PARTUUID,START,SIZE` to
   identify both entries on the same UFS target 0, LUN 0. Cross-check the GPT
   names, unique GUIDs and extents with `sgdisk -i <partition-number> <disk>`
   on the whole LUN. Record the two distinct lowercase PARTUUIDs from GPT.
   Use the read-only boot image with `qcom_ice.use_wrapped_keys=1`,
   `qcom_ufs.readonly=1`, `qcom_qtee.binding=none`,
   `qcom_qtee.volatile_keymint=1` and
   `qcom_qtee.query=keymint-ro-metadata`. Set
   `qcom_ufs.userdata_partuuid=<uuid>` and `qcom_ufs.metadata_partuuid=<uuid>`
   from those entries. A mismatch stops the query before mounting the metadata
   filesystem or opening KeyMint.
3. Confirm that the existing blob meets the supported AES-256-GCM decrypt
   policy and that `BEGIN`, `UPDATE` and `FINISH` succeed on the actual TA.
   Record command names, status and lengths only. A policy mismatch, request
   for configuration or a listener, or upgrade-required status ends the test.
   A successful `FINISH` permits one ephemeral conversion and ICE slot program.
4. Check that the two decrypted 4096-byte units at DUN 0 and 1 have the little
   endian value `0xf2f52010` at byte offset 1024 within each unit. The log
   reports only the result. A read or magic failure proceeds directly to
   cleanup.
5. Check that ICE cleared the slot and that the UFS audit reports matching
   queued, issued and completed counts, one program and one clear, and zero
   writes, unmap and sync commands. Stop after that audit.
6. After a timeout, preserve the serial log for the last SCM phase and reply.
   A terminal completion for that invocation or a vendor-confirmed secure
   world reset that revokes its DMA access is required to establish that the
   firmware released the buffers. A normal-world timeout, quiet logs or an
   unrelated SCM reply cannot establish ownership. With no confirmation,
   leave the allocation retained and stop. Do not publish a clear, reuse the
   pages or continue with a firmware handoff. The current driver does not
   attempt in-place recovery after a timeout.
