# System timeline tracing

The system tracer records scheduler switches and userspace markers on the
same monotonic timeline. It follows the ftrace collection model: start,
record into a fixed overwrite buffer, stop, then read the retained events.
`perf record` still samples a selected task using the PMU.

From an administrative shell:

```sh
trace start
trace mark 'before workload'
# Run the workload here.
trace mark 'after workload'
trace stop
trace dump timeline.json
```

Open the JSON file in Perfetto's trace viewer. Scheduler switches appear as
instant events on CPU tracks with previous and next TIDs. Markers appear on
the calling process and thread's track; their arguments include the CPU.
The file's `dropped` count reports how many older events were overwritten.
The dump replaces the destination only after all pages have been written.
On error, the tool removes its temporary file and exits nonzero.

## ipcbus interface

The host's root may call methods on `/kernel/trace`. Calls from userspace
require real and effective UID 0, effective `CAP_SYS_ADMIN` in the initial
user namespace, and the initial PID namespace. Sharing an ipcbus connection
does not share this authority. These methods exclude their payloads from bus
monitoring. Marker text is stored in kernel memory until overwritten and
should not contain secrets.

| Method | Request | Result |
| --- | --- | --- |
| `Start` | Null | Starts a new empty capture. Returns `EOVERFLOW` when capture IDs are exhausted, or `EBUSY` while running. |
| `Stop` | Null | Freezes the capture. Returns `EALREADY` if already stopped. |
| `Mark` | String of 1–64 printable ASCII bytes | Appends a marker. Returns `ENODATA` if stopped. |
| `Read` | Map with nonnegative integers `capture` and `offset` | Returns `capture`, retained `count`, `dropped`, and `events`. |

Begin reading with capture and offset both zero. The returned capture ID is
positive. Pass it with the number of events already read to fetch the next
page, up to 16 events per reply. An offset equal to the retained count
returns an empty page. Reading before the first capture returns `ENODATA`;
reading an active capture returns `EBUSY`. Starting a new capture invalidates
old IDs (`ESTALE`), so a paged dump cannot combine two captures.

Each event has integer `ts_ns` (boot monotonic nanoseconds), `cpu`, and `tid`
(host thread ID). A scheduler switch has `next_tid`, with zero denoting
an idle task. A marker instead has `tgid` (host process ID) and `text`. The
kernel samples the timestamp and appends under the same lock for both
producers. Timestamps never decrease in the stored order; ties retain
insertion order. JSON timestamps use microseconds with three decimal
places, as required by the Chrome Trace Event format.

## Scope and cost

The scheduler hook performs a single enabled check when tracing is disabled.
During capture, one IRQ-safe lock serializes each event; the write path takes
one clock reading and uses fixed storage for 1,024 events. The scheduler path
never allocates or touches ipcbus. Readers copy at most one page under the
lock and encode it after release. A single system capture is available;
concurrent sessions, live streaming, tracefs and Linux tracepoint binary
compatibility, and PMU sample merging are outside this subset.
