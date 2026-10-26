# Embedded scripts

`script file.js`, `script file.lua` and `script file.py` run a file. Use
`script -l js|lua|py filename` to override its extension, or `-e 'source'` to
evaluate text. With no file the command starts a line REPL; JavaScript is the
default. Python scripts start with `import sys`. JavaScript and Lua have a
global `sys`.

All languages use `sys.call(name, ...)`. The single operation table in
`backend.c` validates arguments and invokes native implementations. Adapters
only convert values, resource references, callbacks and exceptions.

| Operation | Arguments | Result |
| --- | --- | --- |
| `echo` | value | same value, useful for conversion checks |
| `print` | string | null; writes one line to stdout |
| `buffer` | string or bytes | binary buffer |
| `text` | buffer | UTF-8 string, including embedded NULs |
| `file.open` | path, `r`/`w`/`a` | resource |
| `file.read` | resource, maximum bytes | buffer; empty at EOF |
| `file.write` | resource, string or buffer | bytes written |
| `shm.create` | size in bytes | shared memory resource |
| `shm.read` | shared memory resource | buffer containing its window |
| `shm.write` | shared memory resource, string or buffer | bytes written |
| `close` | resource | null; closes or cancels, idempotently |
| `process.spawn` | array of program and arguments | child PID |
| `process.wait` | child PID | exit code, or 128 + terminating signal |
| `timer` | milliseconds, callback | resource; one-shot callback with null |
| `log` | level (0–8), tag, message | null; uses the system log client |
| `conf.get` | key path | value |
| `conf.set` | key path, value | null |
| `conf.delete` | key path | null |
| `bus.call` | object path, method, value | reply value |
| `bus.call_async` | object path, method, value, callback | resource |
| `bus.get` | object path, property | property value |
| `bus.set` | object path, property, value | null |
| `bus.list` | object path prefix | bus object descriptions |
| `bus.timeout` | milliseconds (0 default, -1 forever) | null; applies to later calls |
| `bus.subscribe` | object path, channel, callback | resource |
| `bus.watch` | object path, property, callback | resource |

Paths, names, tags and messages must not contain NULs. Reads and source files
are limited to 16 MiB. Argument arrays for processes contain at most 128 items;
`spawn` uses `execvp`, and an exec failure exits the child with 127. The caller
waits for its children explicitly. No shell is added around arguments.

Values are null, boolean, signed 64-bit integer, double, UTF-8 string, buffer,
array or map with string keys, descriptor or shared memory resource. Nesting is limited to 32 levels; cyclic and
unsupported values raise an exception. JS maps become objects with a null
prototype. Integers outside JS's exact Number range become BigInt; negative
zero stays a double. JS buffers are ArrayBuffer, Python buffers are bytes
(bytearray is accepted too), and Lua
buffers are opaque userdata. Lua UTF-8 strings remain strings; strings that are
not UTF-8 become buffers. Lua arrays use contiguous 1-based integer keys; empty
unmarked tables are maps. `sys.null` preserves null entries in Lua containers.

Native failures raise a JS Error or Lua error table with `errno` and `message`;
Python raises OSError. Async bus callbacks receive a map with `type`, `status`,
`error`, `lost` and `value`. The type is the IPCBUS message type; subscriptions
also receive lifecycle and loss messages. A negative remote status is an error
for synchronous calls and is retained in async messages. Descriptor and shared
memory payloads become resources, including inside arrays and maps. Descriptors
are duplicated with close-on-exec before releasing an IPCBUS message. Closing
an original resource does not invalidate a received copy. Shared memory keeps
the received window and write permissions; reads and writes use that window.

The main loop runs after a file or expression. Timers, calls and subscriptions
remain alive until completion or `close`, even if the script drops the returned
object. A failed resource wrapper cancels its operation before raising an error.
A subscription keeps the loop running until closed. Callbacks may close
themselves and create other operations; exceptions fail the command. Unhandled
JS promise rejections fail the command after the pending jobs run; a handler
attached during those jobs clears the rejection. Queued
events are copied and canceled callbacks are skipped. The REPL also polls stdin
while asynchronous operations are active, and EOF releases pending resources.
The REPL evaluates one line at a time; multiline constructs belong in files.

The builds embed QuickJS-ng 0.10.1, Lua 5.4.8 and MicroPython 1.26.1, using this
system's libc. Lua includes base, coroutine, table, string and UTF-8 libraries.
MicroPython uses its minimum embed configuration plus GC, finalizers, Unicode,
double precision floats, arbitrary precision integers and native stack checks.
The Python stack limit is 512 KiB, below the 1 MiB mapping. The JS heap limit is
32 MiB and the MicroPython GC heap is 4 MiB. OS modules and dynamic module
loaders are not included. MicroPython file imports are disabled; system access
uses the common backend.
