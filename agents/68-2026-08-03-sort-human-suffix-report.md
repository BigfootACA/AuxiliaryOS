# sort human suffix report

Date: 2026-08-03

## Scope

- Compared human-readable suffix grammar with host GNU `sort`.
- Added the large `R` and `Q` suffix ranks.
- Accepted lowercase `k` as the only lowercase suffix alias.
- Stopped treating lowercase `m`, `g`, `t`, `p`, `e`, `z`, `y`, `r` and `q`
  as unit suffixes.

## Regression coverage

- Lowercase `k` and uppercase `K` equivalence.
- Lowercase `m` as ordinary trailing text versus uppercase `M` as a suffix.
- Ordering of `Y`, `R` and `Q` suffixes.

## Verification

- `git diff --check`
- In-tree `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 353 passed, 0 failed.
- Userspace init exited with status 0 and the system powered off normally.
- The source and tests were committed as `963c504`.
