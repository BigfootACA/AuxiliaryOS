# SQLite fixtures of the Android CE unlock tests

Used by `qcom-sp-sqlite-selftest.c`, included by `qcom-sp-sqlite-fixtures.S`.
The comments at their declarations say what the databases hold.

| File | Was the array in `qcom-sp-sqlite-selftest.c` | Added by |
| --- | --- | --- |
| `qcom-sp-sqlite-fixture.bin` | `fixture` | 0d261f449e47 |
| `qcom-sp-sqlite-keystore.bin` | `keystore_fixture` | 0d261f449e47 |

## SHA-256

```
3230d3cface2c37e29576d18b0d98290256f356db9404cc0a18a6107b8e5e37b  qcom-sp-sqlite-fixture.bin
e14518e0283aaecb4956a22e920b1f7697c19ab97ea5d458eb4b969b19451b29  qcom-sp-sqlite-keystore.bin
```

## How they were made from the arrays

`qcom-sp-sqlite-selftest.c` of commit 0cd3400561a0 was compiled for arm64 with
its usual command plus `-fdata-sections`, and each file written with
`objcopy -O binary --only-section=.rodata.<array>`. The bytes were compared with
the `0x..` text of the array and with the object of an unmodified build.

## Why they cannot be made again

The script that created the databases is not in this repository. A database
made again from the description would not have the same bytes or page layout.
