# GCC toolchain matrix

The compiler policy is selected by the actual target drivers.  `make
toolchain-check` validates the driver family, target endianness, C23/C++20,
assembly, BFD ELF linking, and (for GCC LTO) a slim archive, plugin index,
symbol scan, and real driver link.  GCC version numbers are reported for
traceability and are not an eligibility gate.

The existing candidate jobs call the matrix runner:

```sh
python3 utils/run-gcc-matrix.py \
  --phase branch|candidate \
  --toolchains /path/to/toolchains.json \
  --work-dir /path/to/private-work \
  --results-dir /path/to/results
```

`branch` runs LTO0 for each supplied package.  `candidate` runs LTO0 and LTO1.
Each result records the commit, package ID, compiler identity, build log,
diagnostic log, and hashes for representative artifacts.  The runner removes
the cell's private output directory after writing its result.

Every arm64 matrix cell also builds `sm8750_defconfig` in a fresh sibling output
directory.  This selftest-off build complements `full_defconfig`: the original
gate only exercised the full configuration, where selftest symbols were present,
so it could not catch `-Wundef` failures in code compiled with those symbols
unset.
