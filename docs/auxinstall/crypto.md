# Installer cryptography v1

All lengths below are in bytes. Literal strings consist of ASCII bytes
without a NUL terminator. Keys and ids passed to ciphers are binary.

Signatures use pure Ed25519 from RFC 8032, with raw 32-byte public keys
and 64-byte signatures. A key id is the first eight bytes of SHA-256 over
the raw public key. Binding and manifest keys have separate trust roots.

## Key derivation

Use HKDF-SHA-512 (RFC 5869), with the 32-byte release key as IKM and the
16 canonical UUID bytes of the install id as salt. Output is 32 bytes.
The info is one literal label followed by a u16 big-endian byte length
and the UTF-8 bytes of the board serial. The serial is nonempty and must
be valid UTF-8 without NUL. Preserve its bytes without normalization.

| Purpose | Label |
| --- | --- |
| Stage2 and module seals | `AUXOS-STAGE2-v1` |
| Artifact CEK wrapping | `AUXOS-CEK-WRAP-v1` |

## Authenticated encryption

Use RFC 8439 IETF ChaCha20-Poly1305, with a 32-byte key, 12-byte nonce and
16-byte tag. Every AEAD invocation under the same key must use a unique
nonce. Generate random nonces using a cryptographic random generator for
each new CEK envelope and seal. Signers must prevent nonce collisions
under a key, including when reissuing envelopes or sharing a stage2 key
across multiple module and stage2 objects. An existing envelope may be
retransmitted byte for byte.

| Object | Key | Associated data | Wire bytes |
| --- | --- | --- | --- |
| Device CEK envelope | CEK wrapping key | `AUXCEK1` ‖ install id (16) ‖ artifact id (16) | random nonce (12) ‖ encrypted CEK (32) ‖ tag (16) |
| Stage2 seal | Stage2 key | `AUXSEAL1` ‖ type (u8 = 1) ‖ artifact id (16) | random nonce (12) ‖ ciphertext ‖ tag (16) |
| Module seal | Stage2 key | `AUXSEAL1` ‖ type (u8 = 2) ‖ artifact id (16) | random nonce (12) ‖ ciphertext ‖ tag (16) |

Each seal is at most `(2^32 - 1) * 64` plaintext bytes. The binding
record authenticates the stage2 artifact id and the hash of the exact
sealed bytes. The signed manifest authenticates module seal metadata.

## Chunked artifact

Generate a new random 32-byte content key (CEK) and 16-byte artifact id
for each artifact. Never reuse the CEK across artifacts or releases.
Split plaintext into 1 MiB (1048576-byte) chunks. The last chunk is at
most 1 MiB. An empty file has one empty chunk. Number chunks from zero.

The nonce is four zero bytes followed by the u64 big-endian chunk index.
Associated data is `AUXCHK1` ‖ artifact id (16) ‖ total plaintext size
(u64 BE) ‖ chunk index (u64 BE) ‖ final flag (u8, 1 on the last chunk).
Each chunk is ciphertext followed by its tag. Concatenate chunks without
a header. The ciphertext offset of chunk i is `i * (1048576 + 16)`.

The signed manifest carries the total plaintext and cipher sizes and
SHA-256 of the concatenated ciphertext including all tags. Reject
arithmetic overflow, wrong chunk sizes, missing bytes and trailing
bytes. Verify each tag before exposing that chunk's plaintext. The
caller must also check the signed ciphertext digest when consuming a
complete artifact.
