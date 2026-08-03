# sort number comparison report

Date: 2026-08-03

## Scope

- Compared numeric and human-readable ordering with host GNU `sort`.
- Replaced `-n` conversion through `double` with exact decimal string
  comparison.
- Stopped treating exponent text as part of a `-n` value.
- Preserved arbitrary integer and fractional precision without fixed buffers.
- Corrected `-h` ordering so negative values precede positive values and
  suffix magnitude is reversed for negative numbers.
- Normalized signed zero and nonnumeric input consistently.

## Regression coverage

- Exponent-looking text under `-n`.
- Integers beyond floating-point precision.
- Fractional differences beyond floating-point precision.
- Positive and negative human-readable suffixes.

## Verification

- `git diff --check`
- In-tree `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 353 passed, 0 failed.
- Userspace init exited with status 0 and the system powered off normally.
- The source and tests were committed as `3e5f1a3`.
