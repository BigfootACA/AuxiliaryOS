# Signed AVB fixtures

Used by `rollback-selftest.c`, included by `vbmeta-fixture.S`.

| File | Was the array in `vbmeta-fixture.h` | Added by | Content |
| --- | --- | --- | --- |
| `vbmeta-original.bin` | `original_vbmeta` | 608592d90bc4 | signed vbmeta image; its public key is at offset 576 |
| `vbmeta-lower.bin` | `lower_vbmeta` | 608592d90bc4 | second signed image that replaces the first during the test |
| `vbmeta-tag1.bin` | `tag1_vbmeta` | 93c3b51d751e | signed image with a tag-1 hashtree descriptor |
| `vbmeta-tag1-key.bin` | `tag1_key` | 93c3b51d751e | public key of `vbmeta-tag1.bin` |

## SHA-256

```
e1c18549121c16c27260b8bb1b0c6fb5401443ef76579b1d787df2b32b9d727f  vbmeta-original.bin
9dbbadf67485600d65793497bff2271b0cadedaecc7b4c6deacc227f2acb82a3  vbmeta-lower.bin
126cd75d3f881b0c02a9d1d955e94533758cd0e3d520244e667a374c6a597b8a  vbmeta-tag1.bin
3d382e510ab5789f11cbbb3d9da9acbca516aa7cf50715d5b6a5ae65f99e8b95  vbmeta-tag1-key.bin
```

## How they were made from the arrays

`rollback-selftest.c` of commit 0cd3400561a0 was compiled for arm64 with its
usual command plus `-fdata-sections`, and each file written with
`objcopy -O binary --only-section=.data.<array>`. The bytes were compared with
the `0x..` text of the array and with the object of an unmodified build.

## Why they cannot be made again

The images are signed, and the private keys are not in this repository. The
signed contents cannot be changed without new keys and new signatures.
