# Install signing review record

Baseline tip: `14e9496b1f9fe106ce6b224bfb877a1d6bdd8af0`

The branch includes merge commit `082bfd148` for `6ee94bc539` and keeps the
constant-time image digest comparison from `9980c4e7c`, the httpd late-EOF
fix from `14e9496b1f`, and the three-class partition policy with always-deny
GUID precedence.

The install signing path now calls `aux_install_manifest_verify()` directly
through the shared libauxinstall ABI. The old P-256/YAML implementation and
fixtures are removed. Host generation emits an Ed25519 AUXINSTALL1 envelope;
the trust lookup reads 32-byte raw keys from `trust.d/<16-hex-id>`. The test
manifest covers both `boot-image` and `partition-image` and checks the ordered
partition metadata fields.

Verification completed on 2026-11-22:

- `python3 utils/test-install-signing.py` passed the legacy-envelope rejection,
  signature tamper, downgrade, and truncation checks.
- `python3 user/libauxinstall/tests/verify-vectors.py` passed the committed
  provider, crypto, binding, manifest, and hash-tree vectors.
- Fresh build O=: `/home/bigfoot/build-local/test1-install-signing-final-20261122`.
- `TEST_FIXTURES=1 TEST_PROVIDERS=1 RUN_TEST_GROUPS=all bash utils/run-tests.sh -k -q -j1`:
  `PASS: 276 checks, 0 failures`.
- Guest install signing: 6 checks, 0 failures; AUXINSTALL1: 129 checks, 0
  failures; libinstall policy: 43 checks, 0 failures.

Status: READY for two independent security reviews.
