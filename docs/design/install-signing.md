# Installation signing

Installation manifests use the `AUXINSTALL1` envelope implemented by
`libauxinstall`. The envelope contains the magic line, a 16-character
lowercase hexadecimal key ID, a positive version, the JSON body length, the
literal signature length `64`, the body, and a raw Ed25519 signature.

The signature covers every byte through the end of the body, including the
magic, key ID, version, length lines, and fixed signature-length line. The key
ID is the first eight bytes of SHA-256 over the raw 32-byte public key. The
verifier obtains that key from the read-only
`/kifs/etc/auxiliaryos/install/trust.d/<key-id>` directory and rejects missing,
mutable, wrong-sized, or mismatched keys.

The JSON body and its artifact fields are parsed only by
`aux_install_manifest_verify()`. Raw `boot-image` and `partition-image`
artifacts carry `target_partition`, `image_sha256`, `partition_bytes`, and
`partition_sha256` in that order. Raw partition bytes describe the complete
device partition after zero padding, so equal sizes require equal digests.
Every other role must repeat the image size and digest in the partition
fields and leave `target_partition` empty, except `windows-image`, which may
name its target.

Generate an envelope with:

```sh
python3 utils/sign-install-manifest.py manifest.json ed25519.key \
    0123456789abcdef 7 manifest.signed
```

The key may be a 32-byte Ed25519 seed or an Ed25519 PEM private key. The
signer checks that the supplied ID matches the key and never accepts the
legacy envelope.
