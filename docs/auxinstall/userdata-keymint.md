# Runtime userdata metadata lease

The installer supplies Open with the S0 boot header patch level
(`boot_patch_level`, YYYY-MM) and the Android build security patch
(`android_patch_level`, YYYY-MM-DD) from its verified inputs. KeyMint
CONFIGURE takes the numeric `os_version`, `os_patch_level` (YYYYMM), and
`vendor_patch_level` (YYYYMMDD). The boot header has month precision, so
an Android patch later in the same month does not make the header older.

Open and Close at `/kernel/userdata/metadata` require root and the auxinstall
service credential. Open also takes `userdata_partuuid`, `metadata_partuuid`,
and `dm_params`. A boot header from an earlier month latches the KeyMint
disable for the boot and returns EPERM before any provider command. The
read-only State property exposes `patch_older: true` and
`reason: "userdata.shrink.patch_older"` for the UI. The rest of the installer
does not depend on this property.

The native source binds both PARTUUIDs to the read-only UFS layout before
reading the existing vold files. A pending upgraded blob returns EBUSY.
The private session rejects listeners and accepts only the existing
no-auth metadata policy. A TA upgrade requirement returns EKEYREJECTED
and poisons the lease. No upgrade or authentication request is sent.

The mapping owner installs the provider before Open can acquire a key.
Open returns a mapping name and lease only after its kernel continuation
succeeds; the temporary wrapped key is cleared as soon as the continuation
returns. A second successful-path Open returns EALREADY, including after
Close. A poisoned runtime cannot retry. The default runtime reports ENOTSUP
until the wrapped mapping provider is installed.

## Oracle test

Build the arm64 kernel with full selftests, F2FS, `CONFIG_KIFS_BUILTIN=n`
and `TEST_PROVIDERS=1`.
Run this command in the worktree under the host's QEMU admission scheduler:

```sh
env -u QEMU_CPU AUX_SLOTS=20 aux-slot bash utils/tests/userdata-keymint-oracle.sh \
    "$O" "$WP4_ORACLE" "$NEW_RUN_DIR"
```

The script copies WP4's `metadata.img` and `userdata.img` and keeps the
original `keymint-fixture.json` format. Only the second metadata copy is
changed to add a test marker. Both guest disks are opened read-only. The
test provider uses the blob digest to find P and W, authenticates the
encrypted vold file with WP4's test KEK, and verifies the read-only F2FS
superblocks and checkpoint from W through the test mapping. The native
QTEE wire tests separately cover rejection of listeners, authentication
tags, upgrade-required replies, and extra response bytes.
