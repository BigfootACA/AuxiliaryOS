# Shell job-control subset

The shell enables terminal job control when started without arguments on a
terminal. Commands, pipelines and asynchronous jobs then receive private
process groups. A script, `sh -c`, or redirected input keeps the inherited
process group, including asynchronous commands and pipelines. A forked
subshell also keeps its enclosing job's group.

`jobs` lists active jobs. `fg` and `bg` accept an optional positive job number,
with or without `%`, and otherwise select the most recently recorded job.
They require the interactive parent shell. `fg` transfers the terminal before
continuing the job; `bg` continues it without transferring the terminal.
Each original child is tracked as running, stopped or completed. A job is
stopped when every remaining member is stopped. A pipeline's exit status is
the status of its last command, including across repeated stop/resume cycles.

`wait` supports no operand or several positive child PIDs and `%number` job
operands, including a mixture of both. It processes operands in order and
returns the status of the last operand. An unknown operand contributes 127
and does not prevent later operands from being waited for.
`$!` is the last PID of the most recently launched asynchronous job;
waiting for that PID waits for every original pipeline member. A fully
stopped job returns `128 + stop signal` and remains available for `fg`, `bg`
or another `wait`. With no operand, `wait` processes recorded jobs and returns
the last result, stopping if it encounters a fully stopped job. Other direct
children, including adopted children when the shell is PID 1, can be waited
for by PID. Job waits only collect original members and preserve unrelated
adopted children's wait statuses.

Completed background jobs are removed when the interactive prompt or `jobs`
reaps them. The shell does not cache completed job status indefinitely.
An unavailable PID or job returns 127, including a repeated operand whose
status was already consumed. Nonpositive PIDs and symbolic job operands such
as `%+` are unsupported. There are no wait options; unsupported options
return 2. `wait -n` is a Bash extension and is not implemented. Kernel
WSTOPPED/WCONTINUED/WNOWAIT flags belong to the waitid/wait4 syscall ABI;
they are not shell wait options.

There is no `set -m`/`set +m` monitor toggle or `trap` builtin. The shell does
not provide shell-level TERM/HUP trap delivery or automatic HUP/CONT cleanup
on shell exit. Explicit waits and the surrounding service/session lifecycle
govern background process lifetime. These supported operations are not a
claim of complete POSIX shell job-control or trap semantics.

Job registration reserves member storage and command text before publishing
the job. If the table is full or allocation fails, the launch fails with a
diagnostic; its original children receive TERM, stopped children are continued,
and those children are reaped. Partial pipeline creation closes every parent
pipe descriptor, terminates already-started members and reaps them. Process
groups are established in both parent and child with the same group ID;
the parent tolerates EACCES/ESRCH after a child executes or exits.
