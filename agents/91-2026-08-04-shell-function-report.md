# Shell function syntax report

Date: 2026-08-04

## Outcome

The shell now accepts compact function definitions and calls such as
`name(){ ...; }; name`. The fork-bomb form from the report,
`:(){ :&:; };:`, is parsed as shell syntax instead of failing with
`expected command separator`.

Function definitions persist across interactive input lines, function
arguments are exposed through positional parameters, and function names may
override builtins, including the Bash-compatible `:` name used by the
reported command.

## Root cause

The lexer already emitted `(`, `)`, `&`, and `;` tokens, but the parser only
recognized simple and compound commands. It treated the `:` before `()` as a
complete simple command, then reported the following `(` as a missing command
separator. There was also no function table or execution path for retaining a
definition after the AST for one input line was freed.

## Implementation

- Added a function-definition AST node for `name() compound-command` syntax,
  including compact forms with no whitespace.
- Added shell function storage with a bounded table of 64 definitions.
- Added complete AST deep-copy support so function bodies survive input AST
  cleanup and can be cloned safely for recursive calls or redefinition.
- Function calls run before builtin lookup, preserve and restore the caller's
  positional parameters, and work in foreground, pipeline, and background
  execution contexts.
- Trailing redirections on definitions are attached to the compound body.
- Added a regression script using `:(){ ...; true&true; wait; };:` and a
  parameterized function. It exercises the same compact separators while
  keeping the workload finite.

## Verification

All builds used the repository output directory. No separate build directory
was created.

- Incremental ARM64 build: `make -j4 all`
- ARM64 KVM interactive shell test:
  - define `f(){ echo "$1:$#"; }` at one prompt
  - invoke `f alpha beta` at the next prompt and receive `alpha:2`
  - define and invoke a safe compact `:` function containing `true&true` and
    `wait`; it returned to the prompt after reaping the background task
- ARM32 clean build: `make clean`, then `make ARCH=arm -j4 all`
- Final KVM matrix:
  `QEMU_ACCEL=kvm QEMU_CPU=host utils/run-tests.sh -q -k -j 4`
- Final result: `PASS: 86 checks, 0 failures`
- Userspace result: `ktest: 588 passed, 0 failed`
- Shell regression results included:
  - `the POSIX shell script exits successfully`
  - `shell pipelines, grouping and toolbox applets produce the expected output`

The retained final logs are under `/tmp/kernel-tests.tDNLNV`.

The unbounded fork bomb was not run on the host or in the regression suite;
only the parser and equivalent bounded background-job behavior were tested.

## Commit

- `b7f8cc6 sh: support function definitions and calls`

No changes were pushed. `commands.lst` and `kernel.sym.cmd` remain ignored
build products and were not added to the commit.
