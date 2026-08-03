# sort unique stability report

Date: 2026-08-03

## Scope

- Compared keyed and transformed unique ordering with host GNU `sort`.
- Disabled the final whole-line tie-break while sorting for `-u`.
- Kept the stable merge order for records with equal comparison keys.
- Ensured unique output retains the first input record instead of the
  lexically smallest full record.

## Regression coverage

- `sort -k2,2 -u` with distinct records sharing the same key.
- `sort -f -u` with case-folded equal records.

## Verification

- `git diff --check`
- In-tree `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 353 passed, 0 failed.
- Userspace init exited with status 0 and the system powered off normally.
- The source and tests were committed as `abc537f`.
