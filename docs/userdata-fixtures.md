# Userdata encryption fixtures

The fixture tools provide known-key inputs for fscrypt and dm-default-key
work. All keys are deterministic synthetic test material. Never use them with
real userdata images.

## Images

`utils/userdata-image.py create <directory> --format all` creates five
128 MiB images:

* `userdata-ext4-fscrypt.img`: ext4 with an fscrypt v2 encrypted directory.
* `userdata-ext4-android-stock.img`: the Android stock ext4 feature profile.
* `userdata-ext4-android-metadata-csum.img`: the Android metadata-checksum
  ext4 feature profile.
* `userdata-f2fs-fscrypt.img`: F2FS with an fscrypt v2 encrypted directory
  using `IV_INO_LBLK_64`.
* `userdata-f2fs-default-key.img`: the F2FS image with the default-key XTS
  layer applied to metadata and non-FBE blocks. FIEMAP extents identify FBE
  file data that must skip the outer layer.

Each image has a JSON manifest containing its hash, file list and profile or
fscrypt policy. Encrypted images include synthetic keys; F2FS includes
physical extents. The generator mounts loop-backed images and needs
passwordless `sudo -n` for loop setup, mount and unmount. The host also needs
`mkfs.ext4`, `mkfs.f2fs`, `tune2fs`, `dumpe2fs`, `e2fsck`, `fsck.f2fs`, and a
Linux kernel with ext4/F2FS fscrypt support.

```sh
python3 utils/userdata-image.py create /path/to/images --format all
python3 utils/userdata-image.py verify /path/to/images/manifest-ext4-fscrypt.json
python3 utils/userdata-image.py verify /path/to/images/manifest-ext4-android-stock.json
python3 utils/userdata-image.py verify /path/to/images/manifest-ext4-android-metadata-csum.json
python3 utils/userdata-image.py verify /path/to/images/manifest-f2fs-fscrypt.json
python3 utils/userdata-image.py verify /path/to/images/manifest-f2fs-default-key.json
python3 -B utils/test-userdata-crypto.py
python3 -B utils/test-userdata-rw-fixture.py
python3 -B utils/test-userdata-images.py
```

The Android profile images are metadata-only profile checks. The default-key
image is decrypted and hash-checked by the host tool, but not mounted in the
Linux guest because the host kernel has no dm-default-key target. Guest
read/write checks cover the raw ext4 and F2FS fscrypt images.

## QEMU test group

The `userdata` group is host-only; it does not build or boot an AuxiliaryOS
kernel. The Linux reference guest uses the running host release's kernel and
module tree. On Arch hosts, `mkinitcpio` generates a matching initramfs, and
the harness copies the selected filesystem module plus the virtio block and
transport modules, then rebuilds its module index. The host needs
`qemu-system-x86_64` on x86_64 or `qemu-system-aarch64` on aarch64/arm64 with
KVM, `mkinitcpio`, `lsinitcpio`, `depmod`, and passwordless `sudo -n` for
initramfs extraction and loop mounts. `QEMU_X86_64` or `QEMU_AARCH64` can
override the selected QEMU binary.

```sh
aux-slot env \
  O=/path/to/run/runner \
  RUN_TEST_GROUPS=userdata \
  USERDATA_FIXTURE_DIR=/path/to/images \
  USERDATA_QEMU_RUN_DIR=/path/to/run/qemu \
  bash utils/run-tests.sh -k -q -j2
```

The runner checks the crypto vectors, image transformations and manifests,
then starts the Linux guest. It verifies guest writes by remounting the image
on the host and checking the known file contents and filesystem metadata.
`USERDATA_QEMU_FILESYSTEMS=f2fs` (or `ext4`) narrows a rerun to one guest
filesystem; the default is `ext4,f2fs`. Logs are kept in
`$O/kernel-tests.*` and the QEMU run directory when `-k` is used.
