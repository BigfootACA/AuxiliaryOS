# Embedded scripts

`script file.js`, `script file.lua` and `script file.py` run a file. Use
`script -l js|lua|py filename` to override its extension, or `-e 'source'` to
evaluate text. With no file the command starts a line REPL; JavaScript is the
default. Python scripts start with `import sys`. JavaScript and Lua have a
global `sys`.

The JS, Lua, Python and native C adapters use `sys.call(name, ...)`. The single operation table in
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

`script file.c` and `script -l c -e 'source'` compile a complete C translation
unit with TinyCC 0.9.28rc. C requires a file or expression and has no line REPL.
The entry is `int script_main(sys_context*)`, with zero indicating success.
Include `<script-sys.h>` for the versioned, read-only `sys` function table:

```c
#include<script-sys.h>
int script_main(sys_context*c){
	sys_value*text=sys.string(c,"hello",5),*out=NULL;
	if(!text)return 1;
	int rc=sys.call(c,"print",1,&text,&out);
	sys.drop(c,text);
	if(out)sys.drop(c,out);
	return rc;
}
```

C values are opaque and belong to one context. Constructors and `call`, `at`
and `get` return owned values; use `drop` to release them, or `retain` to keep
another reference. `append` and `set` copy their input, including independent
descriptor references. `at` and `get` also copy. String and buffer constructors
copy counted bytes; `bytes` and `key` return borrowed storage that expires when
the value is changed or dropped. Call arguments are borrowed and stay valid
after `sys.call`. API functions returning an integer status use zero or negative
errno; constructors return NULL and set errno on failure. `type` returns
SYS_INVALID for an invalid value; `count` returns zero for a non-container.

`sys.callback` takes a C function, userdata and an optional destructor. On
successful construction the callback owns userdata until the last callback
reference is released; on failure userdata stays with the caller. The event
argument is borrowed for the callback duration; retain it to keep it. Callback
functions return zero or a failure status. Pending operations hold callbacks
and resources even after their wrappers are dropped. Use the `close` operation
to close a resource; dropping a wrapper only releases its reference. Remaining
wrappers are released at shutdown while the compiled code is still mapped.
New operations are refused during engine destruction.

C runs as trusted native code, with the same process permissions and failure
behavior as a native application. It can access memory and issue system calls;
the public API is not a sandbox. It uses this system's libc through explicit
symbols, selected system headers and libtcc1.a under `/usr/lib/script`.
Dynamic library loading is disabled, and unavailable libc symbols fail at
link time. The SDK includes integer, string, memory, stdio, errno, basic math
and varargs headers; it is not a complete development sysroot.

Compilation uses private anonymous RW pages, then publishes text as RX and
rodata as R. Writable data uses separate pages. Permission failures prevent
entry, and code stays mapped until asynchronous callbacks and destructors have
finished. On this kernel, mprotect gaining EXEC performs instruction-cache
publication. This allocation policy does not impose kernel-wide W^X on other
applications.

Call the C API from the entry/callback thread; contexts and values are not
shared between threads or engine instances.

The provisional WASM slice accepts a binary file with `.wasm` or `-l wasm`.
It requires an exported `script_main() -> i32`; zero succeeds and any other
result or trap fails. Text expressions and the REPL are rejected. This entry,
input syntax and the following limits are experimental design choices, not a
stable or user-approved ABI. WASI and the shared `sys.call` import ABI have not
been implemented. No imports are accepted, so guest code has no host system
capabilities in this slice.

WAMR's fast interpreter runs with software memory checks and a limit of
1,000,000 interpreter dispatch units. Start sections and exports named
`__post_instantiate`, `__wasm_call_ctors` or `_initialize` are rejected before
instantiation. The budget covers the sole guest entry and its direct and
indirect guest calls. It bounds dispatches, not elapsed time: one bulk memory
operation can still process the bounded linear memory. Loader and instantiation
work are outside that instruction budget. AOT, JIT, shared memory and threads
are disabled.

The provisional caps are 16 MiB per module, 32 MiB of linear memory and a
256 KiB guest stack. A 64 MiB live allocation budget includes WAMR runtime
metadata, linear memory, allocation headers and the retained module copy.
The caller's input, libc allocation overhead and transient realloc copies are
outside that accounting. There is one runtime owner on one thread per process;
this is not a general concurrent embedding API. The writable module copy is
unloaded before it is freed; it outlives the CLI's input buffer and survives
until engine destruction after `script_shutdown`.

`make wasm-selftest` runs focused host tests with ASan/UBSan (alignment checks
are excluded for WAMR's unaligned operand decoding). The CLI host harness stubs
the other engines and system backend. An ARM64 script build verifies linking;
it does not verify target execution or kernel isolation.
