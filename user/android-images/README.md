# Android image administration

`android-images` is a root-only command used by the installation engine.

`vbmeta FILE info` prints the AVB header, rollback index, and integrity
descriptors. `vbmeta FILE verify KEY` validates the authentication hash and RSA
signature against the raw `avbtool extract_public_key` output. Verification
without a trusted key fails closed. `vbmeta FILE flags N` writes flags only to
unsigned metadata. `vbmeta FILE rollback` prints the top-level rollback index.

AVB flag 1 disables dm-verity hashtree enforcement. Flag 2 disables AVB
signature and descriptor verification. Flag 3 enables both settings. ABL
passes these flags to the verified-boot policy and can boot without the
corresponding integrity check. The command never changes the rollback index,
rollback location, RPMB, or trusted keys.

`super FILE _a list` prints the active metadata slot. `add-group`, `resize-group`,
`remove-group`, `add`, `resize`, and `remove` edit logical partition metadata.
The writer checks both metadata copies, writes the backup copy first, reads it
back, and then writes the primary copy. Any failure restores copies that were
already written.

`libandroidimg` also exposes `android_rollback()` for activation policy. Each
request carries the vbmeta image index for a rollback location and asks the
caller's read-only callback for the device index. The library returns image,
stored and verdict for every location; image below stored is rejected, and an
unknown stored value blocks activation unless the manifest marks that location
unprotected. Rollback indexes are never written. Chain descriptors are
validated but do not manufacture an index for the chained image. Its owner
must verify and read that vbmeta separately.

`abootimg unpack` and `abootimg repack` stream modern boot and vendor boot
payloads with a 32 KiB copy buffer. Each section is limited to 256 MiB and
the padded image to 512 MiB. A vendor boot v4 extraction includes a
`ramdisk-layout.sha256` file that ties the original ramdisk to its table.
Keep that file with the extraction. Re-extract older vendor boot v4
directories with multiple ramdisk fragments before repacking. To change the
v4 ramdisk or table, build a new pair with explicit fragments using `mkbootimg`.

The Android QEMU fixture group uses host `mkbootimg`, `lpmake`, and
`avbtool` to generate images. It processes them in the guest and checks
the resulting disk using host `lpdump` and `avbtool`.
