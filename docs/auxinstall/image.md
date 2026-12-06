# Build a bound installer image

Run the producer on the signing host with Python 3.11 or newer,
cryptography and Android mkbootimg. Use a trusted kernel build directory
containing kernel.kern.gz. Supply the release's uncompressed newc stage2
rootfs, a single Android-format browser public key and the backend's
per-install report key. The producer appends the browser key to the
stage2 build's /etc/adb/adb_keys unless its public key is already present.
RAM installers always retain all build keys. Persistent images retain them
by default. Pass --drop-build-adb-keys only for a persistent image that
should authorize the browser alone.

Pass the backend-generated 32 raw bytes in a file via --report-key. The
producer installs /etc/auxinstall/report.key as a root-owned regular file
with mode 0400 inside sealed stage2 for the root install service.
The outer ramdisk contains
only the signed binding and sealed file under /auxinstall.

Example for a RAM installer with test credentials from libauxinstall:

    python3 utils/auxinstall-image.py --build "$installer_build" \
      --stage2 "$stage2" --kind ram-installer --release "$release" \
      --install-id "$install_id" --serial "$serial" --expires "$session_expiry" \
      --adb-key "$browser_pub" --report-key "$report_key_file" --test-vectors "$vectors" \
      --header-version 0 --dtb "$dtb" --pagesize 2048 --output "$bundle"

For a persistent boot image select the normal stage1 build, pass
--kind persistent and omit --expires. Its signed expiry is UINT64_MAX.
Both kinds require a canonical install UUID, a release identifier and the
device serial. The producer generates a fresh seal nonce and artifact id.
Cache the resulting bundle by install, kind and release for byte-identical
retransmission. Protect test credentials from use in release builds.
The current tree has no stage1 consumer for AUXBIND1, so image production
does not claim that the binding is enforced during boot. Production signers
may still pass files containing the raw 32-byte binding signing seed and
release key via --signing-seed and --release-key; boot enforcement requires
a future stage1 consumer.

Select the boot header and load addresses from the target boot profile.
With v0/v1 a supplied DTB follows the gzip kernel. With v2 it occupies
the required DTB section. With v3/v4 it belongs in vendor_boot.
Supply any required OS version, patch level and command line explicitly.

The output directory is published after packing and hashing succeed.
It contains boot.img and slot-check.json. Companion --init-boot,
--vendor-boot, --dtbo and --vbmeta inputs contribute their lengths and
SHA-256 digests to the same inventory. Each digest covers the exact
image bytes starting at offset zero. The partition name has no slot
suffix. Retain the inventory with the release for readback comparison.

Run utils/test-auxinstall-image.py against the owner-provided vectors.json
to check both image kinds, HKDF, sealing, Ed25519 and Android unpacking.
