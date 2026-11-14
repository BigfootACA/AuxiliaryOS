# Security policy compiler tests

Run `make O=/path/to/build secpolc-selftest` to build the host compiler and run
its tests. The Mbed TLS submodule must be initialized at the pinned revision.

The loader corpus is reproducible from the checked-in source policy:

```sh
make O=/path/to/build secpolc
/path/to/build/utils/secpolc -o /path/to/build/policy.bin tests/secpolc/base.te
python3 tests/secpolc/make-corpus.py /path/to/build/policy.bin /path/to/corpus
```

`manifest.json` lists every file, the currently installed `previous_serial`,
and whether the candidate should be accepted. For a rejected candidate, a
loader test must also check that the previously installed policy remains
active. Structural and semantic mutations have a corrected digest so they
reach the validation they are intended to exercise. Truncation and bad-digest
cases intentionally have an incorrect or absent digest. These samples are
seeds for fuzzing, not a replacement for full loader validation. The unknown
section cases retain every required section; the optional unknown section must
be accepted and the mandatory unknown section rejected.
