# grep POSIX regex report

Date: 2026-08-03

## Scope

- Replaced the hand-written partial regular-expression matcher with libc
  `regcomp()` and `regexec()`.
- Compile all patterns once before opening input files and release every
  compiled expression before exit.
- Use POSIX basic regular expressions by default and POSIX extended regular
  expressions with `-E`; `-i` maps to `REG_ICASE`.
- Preserve the independent fixed-string matcher for `-F`.
- Distinguish a normal non-match from regex execution errors and return grep
  trouble status 2 for compilation or execution errors.
- Updated help to describe the actual POSIX syntax without listing unavailable
  features.

## Regression coverage

- BRE groups and back references through the grep applet.
- BRE escaped repetition operators.
- ERE character classes and bounded intervals.
- Invalid expressions return status 2 before input processing.
- `-F` treats regex metacharacters literally.
- Multiple fixed patterns and multiple regex patterns retain their respective
  compilation behavior.

## Verification

- `git diff --check`
- In-tree `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 351 passed, 0 failed
- QEMU powered off normally with no kernel panic.
- The source and tests were committed as `618a612`.
