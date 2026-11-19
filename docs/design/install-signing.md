# USB installation signing

The installation engine accepts an `AUXINSTALL1` envelope. Its wire layout is

```
AUXINSTALL1\nKEY_ID\nVERSION\nMANIFEST_LENGTH\nSIGNATURE_LENGTH\n
MANIFEST_BYTES
DER_ECDSA_SIGNATURE
```

`MANIFEST_BYTES` are the exact YAML bytes consumed by the installation
engine. The signature covers the magic, key ID, version, manifest length line,
and manifest bytes. `SIGNATURE_LENGTH` is framing and is checked against the
envelope length before verification. The key must be an ECDSA P-256
public key and the key identifier is restricted to ASCII letters, digits,
period, underscore, and hyphen, starting with a letter or digit. The engine rejects malformed or truncated
envelopes before parsing the manifest.

The manifest contains a SHA-256 digest for every image. The engine uses the
shared `user/libinstall/install-stream.h` API to measure encoded sources,
decoded output, and target readback
ranges separately. It only activates the new slot after every stream and
readback succeeds. A failed stream leaves the old slot selected.

For partition writes the engine must use `user/libinstall/install-partition.h`.
Only entries from the authenticated manifest may authorize an INSTALL_TARGET.
The partition policy rejects active-slot targets and ALWAYS_DENY partitions.

The envelope VERSION returned by `install_manifest_verify()` is the sole
rollback counter. The YAML version selects the install-engine schema.
The engine must parse exactly the verified bytes, reject unknown and duplicate
fields, require a SHA-256 per image, and match an authenticated compatibility
identifier against the device before allowing writes. The schema and these
device checks belong to the install-engine. The floor is advanced in
the same durable transaction as slot activation, so a retry or downgrade is
rejected before any target write.

Release image packaging must provision public P-256 PEMs as mode-0444 files under the read-only KIFS path
`/etc/auxiliaryos/install/trust.d/<key-id>.pem`. A release image may contain
several keys during rotation. Ship an image containing the new key, accept
signatures from both keys while old images remain installable, then ship a
later image without the old key. Private keys never enter KIFS. Test keys are
kept in test images. The signing library creates no trust entries. Release
image packaging owns PEM validation and provisioning before production use.

The host command is

```sh
python3 utils/sign-install-manifest.py manifest.yaml publisher-key.pem release-2026 7 manifest.signed
```

It preserves the manifest bytes and writes the signed envelope. The command
validates the P-256 key and bounds the manifest and DER signature sizes.
