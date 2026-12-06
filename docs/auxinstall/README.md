# libauxinstall R1

The C11 library provides framing, signed manifest and boot binding
verification, key derivation and authenticated decryption. It uses the
pinned Monocypher implementation for Ed25519, HMAC-SHA-512 and AEAD.
Clients supply trust lookup, transport I/O and buffers. The library
does not perform installation, resolve partition targets or write
persistent state.

- [Provider protocol](provider.md)
- [Entry points and status queries](entrypoints.md)
- [Events, WASM host calls and transaction journal](events.md)
- [Signed manifest](manifest.md)
- [Cryptography and artifact encodings](crypto.md)
- [Boot binding record](bind.md)

From the repository root, initialize the pinned Monocypher submodule and
run the compile check for the desired target.

```sh
git submodule update --init libs/monocypher/upstream
user/libauxinstall/tests/check-build.sh host /path/to/output
user/libauxinstall/tests/check-build.sh auxiliaryos /path/to/output
user/libauxinstall/tests/check-build.sh emscripten /path/to/output
WASI_SDK_PATH=/path/to/wasi-sdk user/libauxinstall/tests/check-build.sh wasi /path/to/output
```

The host check requires Python `cryptography`. It reconstructs and verifies
the committed wire fixtures and passes the three-chunk ciphertext to the
C test. All vector keys are test only. The AuxiliaryOS target builds the
same selftest for the guest, which runs in the `auxinstall` suite group.
