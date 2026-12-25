# ADB authentication fixtures

Used by `adb-protocol.c`, included by `adb-auth-fixture.S`. The 20-byte token
that was signed stays in `adb-auth-fixture.h`.

| File | Was the array in `adb-auth-fixture.h` | Added by | Content |
| --- | --- | --- | --- |
| `adb-auth-key.bin` | `adb_test_key` | 66714c386ed3 | ADB RSA-2048 public key |
| `adb-auth-signature.bin` | `adb_test_signature` | 66714c386ed3 | SHA-1 signature of the token |

## SHA-256

```
c0455253e714e33defb6dfa456b2831b3c0cfa52e99ddfa5304385e1567fa6f4  adb-auth-key.bin
fc5c437513aec6d22a5250220ba5c2a0d420dbcec3da6660022223ecb2b8f472  adb-auth-signature.bin
```

## How they were made from the arrays

`adb-protocol.c` of commit 0cd3400561a0 was compiled for arm64 with its usual
command plus `-fdata-sections`, and each file written with
`objcopy -O binary --only-section=.rodata.<array>`. The bytes were compared with
the `0x..` text of the array and with the object of an unmodified build.

## Why they cannot be made again

The signature was computed in advance and the private key is not in this
repository. A new signature needs a new key pair and so a new public key.
